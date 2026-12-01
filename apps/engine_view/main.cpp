// engine-view: the window on `systems/renderer`. Everything that draws lives in that module now
// (docs/subsystems/renderer.md); this file is the command line over it — the flags, the window
// and its swapchain, the event loop, the capture, and the one JSON line of statistics that
// scripts and agents read. The renderer itself never sees a surface: engine-view acquires a
// swapchain image, hands it in as the frame's color target with the two semaphores, and
// presents it afterwards, which is the only difference between what this draws and what
// engine-host's `render.capture` draws offscreen.
//
// It is the one app that includes the **backend header set** (docs/subsystems/gfx.md, "The RHI
// surface and the backend surface"): `domain/gfx/backend/vulkan/` for the swapchain and the
// device's instance, `foundation/window/backend/vulkan/surface.h` for the surface, because
// presenting is the one thing here with no engine-neutral form. Everything it hands the renderer
// — the image, its layout, the two semaphores — is in the engine's own vocabulary.
//
// `--frames N --capture out.png` renders N frames and writes the last one as a PNG, then prints
// the statistics line on exit, so there is no need for a human at the window. `--mesh` takes a
// glTF file or a `.clusters` container; a glTF is looked up in the derived-data cache first and
// built into it on a miss. Shaders come from the build's manifest when it is found and
// recompile when their sources change.
//
// Exit codes: 0 ok; 1 runtime error; 2 usage; 3 unavailable (no display, no Vulkan device, no
// 64-bit buffer atomics, no presentation support, or `--raster rt` / `--shadows rt` on a device
// that cannot trace), which tests treat as a skip. A device without mesh shaders is not one of
// them: it draws through the vertex-shader baseline tier.
#include "fly_camera.h"
#include "frame_records.h"
#include "live_water_view.h"
#include "loading.h"
#include "memory_report.h"
#include "pacing.h"
#include "report.h"
#include "session_records.h"
#include "startup.h"
#if ENGINE_VIEW_GAME
#include "game_hud.h"
#include "game_runner.h"
#endif
#if ENGINE_VIEW_WORLD_SOUND
#include "game_sound.h"
#else
namespace engine::renderer {
struct FlightStep;
struct SceneData;
struct SurfTable;
}  // namespace engine::renderer
namespace engine::view {  // the session's sound's seams with the capability out (game_sound.h)
class FlySession;
inline bool sound_hears_world() noexcept { return false; }
inline i64 solo_sound_ns() noexcept { return 0; }
inline void attach_solo_scene(const renderer::SceneData&) {}
inline void attach_session_surf(const renderer::SurfTable&, const renderer::SceneData&) {}
inline void attach_solo_session(FlySession&, f64, f64, f64) noexcept {}
inline void attach_solo_tiles(void*) noexcept {}
inline void set_solo_flight_clock(const auto&) noexcept {}
inline void solo_flight_frame(const renderer::FlightStep&) noexcept {}
inline void print_solo_summary() {}
struct SessionSoundJobs { explicit SessionSoundJobs(auto&) noexcept {} };
}  // namespace engine::view
#endif
#include "time_controls.h"
#include "window_input.h"
#include "world_view.h"  // empty without the world capability (ENGINE_VIEW_WORLD)

#include <core/hash/hash.h>
#include <core/jobs/job_system.h>
#include <core/json/json.h>
#include <core/json/json_value.h>
#include <core/log/log.h>
#include <core/math/math.h>
#include <core/platform/cpu_baseline.h>
#include <core/platform/process.h>
#include <core/platform/thread.h>
#include <core/profiling/startup_trace.h>
#include <core/schema/json_reflect.h>
#include <core/time/time.h>
#include <domain/geometry/cluster_file.h>
#include <domain/geometry/cluster_pages.h>
#include <domain/gfx/backend/vulkan/swapchain.h>
#include <domain/gfx/backend/vulkan/vulkan.h>
#include <domain/gfx/capture.h>
#include <domain/gfx/device.h>
#include <domain/gfx/display.h>
#include <domain/gfx/display_probe.h>
#include <domain/gfx/pipeline_batch.h>
#include <domain/gfx/test_profile.h>
#include <foundation/bench/machine_state.h>
#include <foundation/image/png.h>
#include <foundation/input/input.h>
#include <foundation/input/input_log.h>
#include <foundation/io/vfs.h>
#include <foundation/tunables/tunables.h>
#include <foundation/window/backend/vulkan/surface.h>
#include <foundation/window/window.h>
#include <systems/renderer/camera_path.h>
#include <systems/renderer/capture.h>
#include <systems/renderer/early_pipelines.h>
#include <systems/renderer/flythrough.h>
#include <systems/renderer/gpu_scene.h>
#include <systems/renderer/lighting.h>
#include <systems/renderer/page_source.h>
#include <systems/renderer/reference.h>
#include <systems/renderer/request.h>
#include <systems/renderer/scene.h>
#include <systems/renderer/scene_renderer.h>
#include <systems/renderer/settings.h>
#include <systems/renderer/temporal_change.h>
#include <systems/renderer/terrain_tiles.h>
// The participating medium (brief-volumetrics: systems/volumetrics, roadmap R47 and W45): linked
// where the capability is configured, and without it a scene's `medium` block is carried and not
// drawn.
#if ENGINE_VIEW_VOLUMETRICS
#include <systems/volumetrics/volumetrics.h>
#endif
#include <systems/renderer/terrain_time.h>
// The collision debug draw (P62; scene_collision.md, "Seeing the collision"): linked with the
// walker's collision.
#if ENGINE_VIEW_WALK_PHYSICS
#include <systems/scene_collision/collision_draw.h>
#endif

#include <engine_build_stamp.h>
#include <schemas/scene.h>

#if ENGINE_VIEW_ANIMATION
#include "animation.h"
#include "player.h"  // empty without the animation and hotload capabilities

#include <core/ids/id128.h>
#include <domain/ecs/sim_world.h>
#include <domain/ecs/world_commands.h>
#include <domain/sim/tiers.h>
#include <systems/animation/animation.h>
#endif
#if ENGINE_VIEW_WATER
// Wading (brief-water, roadmap S63; docs/subsystems/water.md, "Wading").
#include <systems/renderer/terrain.h>
#include <systems/water/query.h>  // a game module's water at a point (A43)
#include <systems/water/water.h>
#endif

#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <thread>
#include <type_traits>

using namespace engine;

namespace {

ENGINE_LOG_CATEGORY_DEFINE(log_view, "view");

// ---- the interactive camera's parameters (fly_camera.h) ---------------------------------------
//
// Read once, when a live session starts, and written into its session header: a replay flies with
// the numbers its recording was flown with, so changing one of these never changes what an old
// log replays to. They are the owner's to tune with `--tunable name=value` or `--tunables <file>`.
tunables::Int fly_tick_hz{"view.fly.tick_hz", 240, 30, 4000,
                          "Fixed ticks per second the interactive camera integrates at; frames "
                          "sample it at tick boundaries"};
tunables::Float fly_speed{"view.fly.speed", 0.0, 0.0, 1.0e6,
                          "Interactive camera speed in metres per second; 0 flies a tenth of the "
                          "scene's bounding radius a second, whatever the scene's scale"};
tunables::Float fly_fast{"view.fly.fast", 4.0, 1.0, 1000.0,
                         "Speed multiplier while the fast action (Shift) is held"};
tunables::Float fly_slow{"view.fly.slow", 0.25, 0.001, 1.0,
                         "Speed multiplier while the slow action (Alt) is held"};
tunables::Float fly_look{"view.fly.look", 0.0022, 1.0e-5, 0.1,
                         "Mouse-look sensitivity, radians per pixel of pointer motion"};
tunables::Float fly_turn_rate{"view.fly.turn_rate", 2.5, 0.01, 100.0,
                              "Stick turn rate, radians per second at full deflection"};
tunables::Float fly_pitch_limit{"view.fly.pitch_limit_deg", 89.0, 1.0, 89.9,
                                "How far the interactive camera may pitch up or down, degrees"};

// Not part of a session: it bounds what a window does to the desktop it is on, whatever is flown
// in it (docs/subsystems/apps.md, "Pacing"). Every present of a windowed swapchain goes through
// the desktop's compositor, and a small window that presents as fast as it can presents thousands
// of times a second: measured on 2026-09-28, nothing on the desktop repainted for as long as such
// a window lived, and for most of a minute after it had closed.
tunables::Int present_max_hz{"view.present.max_hz", 120, 0, 100000,
                             "The most presents a second a window makes when its display does not "
                             "pace it (mailbox, immediate, --pace off); 0 removes the ceiling"};

// clang-format off
constexpr const char* k_usage =
    "usage: engine-view [--width <px>] [--height <px>] [--frames <n>] [--capture <file.png>]\n"
    "                   [--capture-every <n>] [--temporal <file.json> [--temporal-from <n>]]\n"
    "                   [--no-vsync] [--adapter <index>] [--validation] [--grid <n>] [--log <spec>]\n"
    "                   [--shaders <manifest.json>] [--lod <px>] [--no-cull] [--no-occlusion] [--no-cone]\n"
    "                   [--raster direct|hw|vertex|sw|auto|rt] [--sw-px <px>] [--view <mode>] [--orbit <d>]\n"
    "                   [--mesh <file.gltf|file.glb|file.clusters>] [--scene <file.json>]\n"
    "                   [--grid-instances <n>] [--no-cache] [--ddc <dir>] [--materials <dir>] [--no-lights]\n"
    "                   [--sun <azimuth,elevation>] [--sun-rate <game s per real s>] [--orbit-lights]\n"
    "                   [--time-of-day <hours>] [--exposure <stops>] [--exposure-ev100 <ev>]\n"
    "                   [--ground-time <game s>] [--no-texture-sharing] [--dither on|off]\n"
    "                   [--water-quality low|high]\n"
    "                   [--deform none|identity|wave|lattice] [--deform-amplitude <a>] [--rt-templates]\n"
    "                   [--rt-budget-mib <n>] [--time-rate <game s per real s>]\n"
    "                   [--stream] [--page-budget <MiB>] [--upload-budget <KiB>]\n"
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
    "                   [--interactive] [--start <x,y,z> <yaw,pitch>] [--walk]\n"
    "                   [--record-input <log.jsonl>]\n"
    "                   [--replay-input <log.jsonl>] [--windowed]\n"
    "                   [--inject-input <log.jsonl>] [--input-map <map.json>]\n"
    "                   [--game <module.dll> [--game-state <state.json>]] [--report <report.json>]\n"
    "                   [--startup-trace <trace.json>] [--memory-report]\n"
    "                   [--memory-report-floor-mib <n>]\n"
    "                   [--present <mode>] [--swapchain-images <n>] [--frames-in-flight <n>]\n"
    "                   [--pace auto|display|off] [--present-max-hz <n>] [--borderless] [--fullscreen]\n"
    "                   [--no-present-timing]\n"
    "                   [--present-bits auto|8|10] [--present-format auto|sdr8|sdr10|hdr10|scrgb]\n"
    "                   [--peak-nits <n>] [--paper-white-nits <n>]\n"
    "                   [--tunables <file.json>] [--tunable <name=value,...>]\n"
    "       engine-view --version    the commit this binary was built from, as one JSON line\n"
    "\n"
    "  --frames <n>     render n frames, then exit (0: until the window closes)\n"
    "  --capture <file>  write the last frame (implies --frames 60 when unset): a PNG (.png), or\n"
    "                   its linear light as a half-float OpenEXR (.exr; 1.0 the picture's white)\n"
    "                   with <stem>.codes.json, the histogram of the codes it was stored in. An\n"
    "                   hdr10, scrgb or linear picture is captured as .exr only\n"
    "  --capture-every <n>  offscreen, with --capture: also write every n-th frame, drawn at that\n"
    "                   frame, as <capture>-<frame>.png (a time-lapse's sand as it stood then)\n"
    "  --temporal <file>  plain offscreen run: the change between consecutive displayed frames\n"
    "                   from --temporal-from <n> (default 0) on, median to p99.9 by luma band,\n"
    "                   and each frame's mean level, as JSON (renderer.md, \"The change between\n"
    "                   frames, as the eye sees it\")\n"
    "  --grid <n>       heightfield resolution, n x n vertices (default 257)\n"
    "  --procedural <n> which scene an absent --mesh builds: heightfield (default), or\n"
    "                   shredded-atlas, the UV-atlas LOD stress fixture (geometry.md)\n"
    "  --uv-seams <r>   what a LOD collapse may do at a UV atlas island edge: none, protect\n"
    "                   (default), or lock. --normal-seams <r> is the same at a hard edge\n"
    "  --uv-weight <n>  UV weight in the simplifier's error metric, in thousandths (default\n"
    "                   500); --normal-weight <n> the same for normals (default 0). All four\n"
    "                   are part of the derived-data cache key\n"
    "  --mesh <file>    render a mesh instead of the heightfield: a glTF 2.0 or GLB file (one\n"
    "                   cluster DAG per primitive; materials with their base-color,\n"
    "                   metallic-roughness, and normal textures from the file), or a .clusters\n"
    "                   container that already holds one\n"
    "  --scene <json>   {\"meshes\":[{\"path\":\"...\"}],\"instances\":[{\"mesh\":0,\"translation\":[x,y,z],\n"
    "                   \"rotation\":[x,y,z,w],\"scale\":[x,y,z]}]}; paths are relative to the file\n"
    "  --grid-instances <n>  place the loaded mesh n x n times with varied rotation and scale\n"
    "  --no-cache       always build a glTF from source; do not read or write ddc/clusters\n"
    "  --ddc <dir>      the derived-data root (default: <repo>/ddc, found beside AGENTS.md)\n"
    "  --materials <dir>  the material pack a generated mesh's parts fall back to (default:\n"
    "                   <repo>/content/materials, whatever --ddc says; none in a test)\n"
    "  --no-texture-sharing  upload every mesh's own copy of its textures. By default the scene\n"
    "                   uploads one texture per distinct image content and every mesh that samples\n"
    "                   it shares it; this is the old behaviour, for measuring what that saves\n"
    "  --lod <px>       screen-space error threshold in pixels for LOD selection (default 1)\n"
    "  --foliage-lod <px>  the coverage errors' threshold: a leaf card replaces the leaves once what it\n"
    "                   changes projects to this or less (default renderer.lod.foliage_px, 5)\n"
    "  --lod-fade <f>   the foliage switch's cross-fade half band, a fraction of the threshold\n"
    "                   (default renderer.lod.fade, 0.1; 0 switches at once)\n"
    "  --no-cull        draw every leaf cluster; no GPU culling or LOD selection\n"
    "  --no-occlusion   skip two-pass occlusion culling (hw mode only; on by default)\n"
    "  --no-cone        skip backface culling of clusters by their normal cones (on by default)\n"
    "  --no-lights      only the sun and the sky; no point lights: neither the stand-in's two nor\n"
    "                   the scene's fires' and lamps' (a fire still burns in the medium).\n"
    "                   render.*'s settings.lights and settings.scene_lights\n"
    "  --no-stand-in-lights, --no-scene-lights\n"
    "                   each half of --no-lights alone (R256): the stand-in's two point lights\n"
    "                   off and the scene's kept (settings.lights), or the scene's fires' lights\n"
    "                   and lamps off and the stand-in's kept (settings.scene_lights)\n"
    "  --sun <az,el>    where the sun starts, degrees: azimuth in the ground plane from +x towards\n"
    "                   +z, elevation above the horizon (default: the renderer.sun.* tunables,\n"
    "                   48.37,53.03), still unless its day runs (--sun-rate). Refused for a scene\n"
    "                   with a sky, whose sun stands where its hour puts it: give --time-of-day\n"
    "  --sun-rate <r>   run the sun's day at r game seconds per real second (default: the\n"
    "                   renderer.sun.rate tunable, 0): it turns once a game day round the pole on\n"
    "                   the arc through its start, tilted renderer.sun.arc_tilt_deg (40), and\n"
    "                   fades below the horizon. The day is in real seconds: --world-rate never\n"
    "                   moves it; [ and ] step it in an --interactive window. The summary's \"sun\"\n"
    "                   block says where it ended\n"
    "  --day-length <s>  the same as the day's length in real seconds: --sun-rate 86400/s (3600\n"
    "                   is a sixty-minute day, 0 a still sky)\n"
    "  --world-rate <r>  world seconds per real second (default 1, real time): the clock the\n"
    "                   water, the fires and smoke, the trees' sway and the cloud drift run on, and\n"
    "                   the dunes' time-lapse with them (it runs --time-rate game seconds a world\n"
    "                   second); 0 pauses them all while the sky keeps its pace. , and . step it in\n"
    "                   an --interactive window (renderer.md, \"One world clock, and the day's\n"
    "                   length\")\n"
    "  --sky-disc-scale <k>  a scene with a sky: draw the sun's and the moon's discs k times their\n"
    "                   angular size (1 physical, to 20), each the dimmer by k squared so their\n"
    "                   light is unchanged (the scene's Sky.disc_scale)\n"
    "  --time-of-day <h>  a scene with a sky (renderer.md, \"The sky\"): start its clock at hour h\n"
    "                   (17.5 is 17:30) of the day its ground stands at, rather than the ground's\n"
    "                   own hour (a civil sky: hour h of its own clock); --sun-rate runs it on.\n"
    "                   The summary's \"sky\": the solar hour, the day, the sun, the moon, the EV\n"
    "  --ground-time <s>  a --scene file's ground at game time s, in place of its terrain's own\n"
    "                   `time` (94608000 is three years): the mesh is built there, whatever stands\n"
    "                   on the ground stands on it, and a sky's clock starts from it.\n"
    "                   render.load's ground_time_s\n"
    "  --exposure <s>   a sky's exposure s stops brighter than its rule (renderer.md,\n"
    "                   \"Exposure\"); --exposure-ev100 <ev> holds it at that exposure value\n"
    "                   instead (15 a sunlit scene, -3 a moonlit one); a scene with no sky\n"
    "                   has no exposure to set, and a line says so. - = and 0 in a window\n"
    "  --dither on|off  triangular noise of one code step of the colour target added to the picture\n"
    "                   at its output encode, a function of the pixel alone, so a slow gradient (a\n"
    "                   dusk sky) is a fine grain instead of bands (default on; renderer.md, \"The\n"
    "                   output encode\"). render.*'s settings.dither\n"
    "  --water-quality low|high  high (the default): water is translucent by volume, the ground\n"
    "                   under it seen through the surface, dimmed and tinted by each body's\n"
    "                   absorption and scattering; low: the surface alone, its bottom colour\n"
    "                   painted by the depth (water.md). render.*'s settings.water_quality\n"
    "  --orbit-lights   the two point lights orbit the scene as the frame number advances (off:\n"
    "                   they stand where frame 0 puts them)\n"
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
    "                   sentence `engine-cli gpu.adapters` reports for it\n"
    "  --shadow-ray-distance <m>  hybrid: metres from the eye the rays answer within (default 100)\n"
    "  --shadow-ray-band <m>  hybrid: metres past that over which the maps take over (default 20)\n"
    "  --shadow-cascades <n>  csm: cascades, 1 to 4 (default 4); a frame whose first cascades\n"
    "                   already hold the whole scene draws fewer\n"
    "  --shadow-map <texels>  csm: texels a side per cascade, a power of two (default 2048)\n"
    "  --shadow-distance <d>  csm: how far from the camera the cascades reach (default: the far\n"
    "                   side of the scene's bounds)\n"
    "  --no-medium     do not draw the scene's participating medium (its `medium` block: the dust\n"
    "                   haze, the crest plumes, the far clouds; docs/subsystems/volumetrics.md)\n"
    "  --medium-debug <froxels|plumes|clouds>  draw one of the medium's sources alone, for a look\n"
    "  --collision-draw  draw what the walker collides with over the picture, depth-tested: every\n"
    "                   held tile's proxy triangles as wireframe (a colour a body, the walker's\n"
    "                   tile brighter), the ground's collision lattice, the walker's capsule; the\n"
    "                   tiles round the walker, or round the eye in flight\n"
    "                   (docs/subsystems/scene_collision.md, \"Seeing the collision\")\n"
    "  --collision-draw-radius <m>  draw the tiles within this of the walker (default: the\n"
    "                   collision ring's, walk.collision.radius_tiles)\n"
    "  --no-shadow-casters  with rt shadows, drop what the normal-cone test culls from the\n"
    "                   shadows too. By default a cluster that faces away from the camera is\n"
    "                   kept out of the picture but still built into the frame's acceleration\n"
    "                   structures, so a card seen from behind casts its shadow; this is the old\n"
    "                   behaviour, for measuring what that costs and restores\n"
    "  --raster <mode>  direct: mesh shaders to color with a depth buffer; hw (default), vertex, sw,\n"
    "                   auto: the visibility buffer through mesh shaders, a vertex shader (the\n"
    "                   baseline tier, chosen automatically without mesh shaders), software, or\n"
    "                   both split by size; rt: ray queries against cluster acceleration structures\n"
    "                   built every frame from the cull output (NVIDIA RTX only; exit 3 elsewhere)\n"
    "  --sw-px <px>     auto mode: clusters narrower than this go to the software rasterizer (32)\n"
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
    "                   G ground mask, B roughness; capture as linear EXR)\n"
    "  --orbit <d>    orbit at a fixed distance instead of breathing between 8 and 36 units;\n"
    "                   distances scale with the scene radius (10 for the heightfield)\n"
    "  --deform <mode>  deform every instance through the per-frame deformed-vertex pool\n"
    "                   (experiment E25): identity writes the rest pose, wave displaces along the\n"
    "                   vertex normal, lattice runs a 3x3x3 cage over the mesh's bounds\n"
    "  --deform-amplitude <a>  displacement as a fraction of the mesh's bounds (default 0.02)\n"
    "  --deform-pool-mib <n>  the deformed-vertex pool's budget in MiB (default 8). The pool is\n"
    "                   suballocated per frame from the visible list, so this bounds what the\n"
    "                   frame's cut may deform; pairs that do not fit draw their rest pose and are\n"
    "                   counted in deform_overflow_entries. Clamped down to what a block per\n"
    "                   instance's whole mesh would have taken\n"
    "  --stream         geometry pages stream on demand (04 §4.3 step 3, §4.9): the GPU holds a\n"
    "                   budgeted subset of the scene's cluster pages, the cull pass draws what is\n"
    "                   resident and asks for what it is missing, and the picture converges. The\n"
    "                   summary's \"streaming\" block says what it cost. Refuses --deform, a\n"
    "                   skinned scene, and --rt-templates, each with a reason on stderr\n"
    "  --page-budget <MiB>    the residency budget over the scene's page bytes; 0 (the default) is\n"
    "                   every page, which is streaming with nothing to evict. Implies --stream\n"
    "  --upload-budget <KiB>  page payload one frame may copy into the pool (default 256 KiB); a\n"
    "                   value under the largest page is raised to it. Implies --stream\n"
    "  --page-budget-pct <n>  the same budget as a percentage of this scene's page bytes, which\n"
    "                   is how a budget is thought about and cannot be said before the load.\n"
    "                   Overrides --page-budget. Implies --stream\n"
    "  --page-source <s>  where a streamed page's bytes come from: auto (the default: the meshes'\n"
    "                   .clusters containers when every mesh has one, host memory otherwise),\n"
    "                   file (refuse to run if they do not), or host (the SceneData the load\n"
    "                   produced, which is what streaming saved no host memory with)\n"
    "  --fly <a> <b> <n>  a scripted fly-in over n frames, from a mesh radii to b, interpolated\n"
    "                   geometrically because what a LOD cut answers to is the ratio of\n"
    "                   distances. Overrides --orbit and sets --frames when it is not set\n"
    "  --rt-templates   --raster rt: build one cluster template per cluster at load and\n"
    "                   instantiate the cut's templates each frame instead of rebuilding the CLAS\n"
    "  --rt-budget-mib <n>  the most device memory the per-frame cluster acceleration structures\n"
    "                   may take (default: the renderer.rt.budget_mib tunable, or when that is 0,\n"
    "                   its default, a sixteenth of the device's memory, 512 to 4096). They are\n"
    "                   sized by what the frames build, a step above it; a frame that wants more\n"
    "                   than the budget holds drops whole instances' structures, shadow casters\n"
    "                   first, and the summary's \"rt\" block counts it\n"
    "  --time-rate <r>  run a dune terrain's game time at r game seconds per world second (a frame\n"
    "                   is 1/60 s; times --world-rate per real second, and the sky never follows\n"
    "                   it): the field is re-evaluated off the frame whenever its fastest\n"
    "                   band will have moved a quarter of a sample (renderer.terrain.move_fraction)\n"
    "                   and the terrain blended between the last two fields every frame, no vertex\n"
    "                   moving more than that fraction of the spacing in one frame. Offscreen a late\n"
    "                   field is waited for; in a window the sand runs a latency behind game time\n"
    "                   and slows for a late field. , and . step the world's rate it rides. The\n"
    "                   summary's \"time_lapse\" block says how often and what it cost\n"
    "  --terrain-rings  draw a dune terrain's ground near the camera at the rings' finer grids\n"
    "                   (terrain.rings.*: 50 cm to 250 m, 1 m to 1 km by default) beside the\n"
    "                   scene's own, rebuilt round the camera as it moves and swapped in whole in\n"
    "                   one frame; with --time-rate they move with the rest of the sand. Built at\n"
    "                   load, round the camera's first position; the summary's \"time_lapse\"\n"
    "                   block counts the re-centres\n"
    "  --terrain-tiles  draw the ground from the world's tiles: 32 m tiles by default, at a grid\n"
    "                   a ring of the world's tile ring (its \"ground_cells\"), handed over as the\n"
    "                   ring moves, so the ground never ends. A ground that is a tile set\n"
    "                   (terrain.tiles) or a world block's \"ground\": true is drawn so without it;\n"
    "                   this asks it of any other ground right to the millimetre (the dunes'). It\n"
    "                   replaces --terrain-rings; the walker's collision stands on the same tiles\n"
    "  --terrain-far <n>  far levels of ground past the world tiles' outermost ring, each twice\n"
    "                   the spacing and reach of the one inside it, out to where the air takes\n"
    "                   the ground (0 to 8; default renderer.terrain.far_levels, 6)\n"
    "  --terrain-far-error-px <px>  derive far spacing from a measured scene error (0: ratio 4)\n"
    "  --terrain-far-error-per-m <m/m>  measured height-error envelope per metre of spacing\n"
    "  --terrain-far-ratio <n>  explicit spacing / outer ring spacing; overrides the error rule\n"
    "                   (1 to 128; 0, the default, is no override)\n"
    "  --animate [clip] play a skinned glTF's animation: the skin becomes a skeleton, a clip is\n"
    "                   ticked at the fixed step, and every instance is skinned through the same\n"
    "                   deformed-vertex pool --deform uses. The optional value names the clip by\n"
    "                   name or by index among the skin's clips; with none, the first one plays.\n"
    "                   With --grid-instances every copy gets its own phase offset, so a crowd is\n"
    "                   not in lockstep. A scene file says it per instance, in an \"animation\"\n"
    "                   block: {\"clip\":\"Run\",\"speed\":1.5,\"phase\":0.4}\n"
    "  --morph <n>=<w>  play morph channel <n> at weight <w> through the deform chain's **static\n"
    "                   shape** stage, which is cached per instance and costs nothing per frame.\n"
    "                   <n> is the channel's name (glTF's extras.targetNames) or its index.\n"
    "                   Repeatable; an unknown name is a usage error rather than a silent zero\n"
    "  --morph-animate [clip]  play a clip's weight tracks through the **pose** stage, per frame,\n"
    "                   on top of whatever --morph set. Channels the clip does not name keep the\n"
    "                   asset's own default weights. The clips come from the mesh file, with or\n"
    "                   without a skin; the optional value names one by name or by index among\n"
    "                   the clips that have weight tracks, and with none the first one plays\n"
    "  --static-shape-kib <n>  the budget for the static shape caches (default 4096). An instance\n"
    "                   that gets none runs its static stage every frame over the cut: the same\n"
    "                   picture, more work, and the summary says how many were cached\n"
    "  --anim-speed <x> multiply every animated instance's playback rate (default 1)\n"
    "  --anim-lod on|off  let the camera decide each character's animation tier (default on):\n"
    "                   an observer per view of the layout, the side monitors weighted below the\n"
    "                   centre, sim::TierAssignment over the animated instances' positions, and\n"
    "                   the changes through the animation capability's own hooks. Off animates\n"
    "                   every instance at LOD0, which is what every build before this one did\n"
    "  --anim-lod-scale <x>  multiply the tier band boundaries (default 1): 2 puts everything one\n"
    "                   band nearer and animates the crowd finer, 0.5 coarser\n"
    "  --views <how>    single (default: one rectilinear view over the whole target); surround3:\n"
    "                   three views with per-monitor off-axis frusta, the target divided in three;\n"
    "                   panini: one view rendered rectilinear into an oversampled source and\n"
    "                   resampled with a Panini projection (experiment E9, plan 04 §4.6)\n"
    "  --side-yaw <d>   surround3: degrees the side monitors are turned inward (default 0, flat)\n"
    "  --panini-d <d>   panini: 0 is the ordinary rectilinear picture, 1 the classic Pannini\n"
    "                   (default 1); larger d compresses the periphery harder and needs a wider\n"
    "                   source, which the summary reports as the oversampling factor\n"
    "  --peripheral-lod <m>  multiply the LOD pixel threshold outside the attention region by m:\n"
    "                   surround3's side monitors, which a surround player reads peripherally\n"
    "  --reference <n>  render the reference path tracer at n samples per pixel instead of the\n"
    "                   real-time frame (plan 04 §4.8): no window, no swapchain, one converged\n"
    "                   picture written by --capture and one JSON summary line. Needs a device\n"
    "                   with cluster acceleration structures and ray queries, and settings that\n"
    "                   build them (the default --shadows auto does)\n"
    "  --bounces <n>    --reference: scattering events after the primary hit (default 3). 1 is\n"
    "                   direct lighting plus one bounce, which is what the resolve approximates\n"
    "  --finest         --reference: build the acceleration structures from the finest clusters\n"
    "                   (LOD threshold 0) rather than from the frame's own cut, so the picture is\n"
    "                   a reference for the source geometry and not for the geometry LOD chose\n"
    "  --spp-batch <n>  --reference: samples per dispatch (default 8); smaller keeps each\n"
    "                   submission short and reports progress more often\n"
    "  --camera-path <f>  fly a camera path (engine.scene.CameraPath): keyframes of position,\n"
    "                   look-at or orientation and field of view. --frames resamples it; without\n"
    "                   it the path's own frame count is flown\n"
    "  --overlay <m>    a landmark overlay (engine.scene.Overlay): a local manifest from content\n"
    "                   hashes to files, which replace the scene's meshes that name those hashes\n"
    "  --offscreen      render without a window, into the renderer's own target, at --width x\n"
    "                   --height whatever the display is (11520x2160 on any machine)\n"
    "  --benchmark <f>  offscreen: fly the path and write one engine.scene.FrameRecord per frame\n"
    "                   to <f> (JSON lines: GPU ms per pass, visible pairs, page uploads and\n"
    "                   evictions), then an engine.scene.FlythroughSummary with the median, p95\n"
    "                   and p99 per pass, which is also the summary line on stdout\n"
    "  --repeat <n>     --benchmark: fly the path n times (default 3); a frame's figure is the\n"
    "                   median of its repeats\n"
    "  --warmup <n>     --benchmark: frames at the path's first camera before each repeat\n"
    "                   (default 240), so the clocks are up and the history is the same\n"
    "  --warmup-seconds <s>  --benchmark: and at least s seconds of them (default 2): a fast\n"
    "                   card needs time, not frames, to bring its clocks up\n"
    "  --census         --benchmark: fly the path again, untimed, reading each frame's visible\n"
    "                   list back: visible pairs by DAG level and by mesh, per frame\n"
    "  --census-pixels  --census, and the pixels each mesh covers from an id capture per frame:\n"
    "                   the frame a landmark comes into view is the frame its count leaves zero\n"
    "  --verify-occlusion  fly the path twice more, with and without occlusion culling, and\n"
    "                   compare the (instance, cluster) under every pixel and every colour byte\n"
    "  --marker-captures <d>  offscreen: write a PNG of every marker frame of the path into <d>\n"
    "  --capture-channels <list>  offscreen --capture and --marker-captures: also read back ids,\n"
    "                   depth and/or normals (e.g. ids,normals), written beside each PNG as\n"
    "                   <stem>.ids.bin + .ids.json, <stem>.depth.png and <stem>.normals.png;\n"
    "                   motion (with renderer.reconstruction.inputs) as <stem>.motion.bin + .png;\n"
    "                   color and light (also in a window) are the picture as <stem>.png and as\n"
    "                   <stem>.exr + <stem>.codes.json, so --capture x.png --capture-channels light\n"
    "                   writes both of one frame\n"
    "  --require-quiet  --benchmark: measure nothing on a busy machine; exit 4 instead\n"
    "  --wait-quiet <s> --benchmark: wait up to s seconds for a quiet machine, then run anyway\n"
    "  --terrain-async  offscreen: the ground's rebuilds run behind the frames, as a window's do,\n"
    "                   instead of inside the frame that asks for them (a replay that measures\n"
    "                   what a window's walker meets)\n"
    "  --world          stream the scene tile by tile round the camera (the world capability,\n"
    "                   docs/subsystems/world.md): its ruins entries are assembled a tile at a time\n"
    "                   as the ring activates them — blocks in the inner ring, sections beyond —\n"
    "                   and dropped when it lets them go. A scene file's \"world\" block does the\n"
    "                   same with its own rings; without either the scene is read whole. Rigid and\n"
    "                   rasterized: refuses --raster rt, --shadows rt and --deform\n"
    "  --world-instances <how>  a streamed scene's own instances: tiles (default), each tile's\n"
    "                   trees in the distance form its ring allows (renderer.md, \"Authored\n"
    "                   instances per tile\"); whole, every one in the scene's prefix as before\n"
    "  --far-forest <on|off>  a streamed scene's own trees past what the ring's tail draws, as\n"
    "                   their coarsest forms merged per world tile (renderer.md, \"The far\n"
    "                   forest\"); on by default\n"
    "  --world-log <f>  --world: one engine.world.TileFrame per update (tiles, events, the ring's\n"
    "                   microseconds, each consumer's share), then the run's summary\n"
    "  --world-handover <f>  --world offscreen: fly the path again, untimed, and at every tile that\n"
    "                   changes representation draw the frame with its old and its new instances;\n"
    "                   one engine.world.TileHandover per change: what popped\n"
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
    "                   build has physics, and follows the ground without it; the title says which\n"
    "  --start <x,y,z> <yaw,pitch>  --interactive: start the camera here, metres and degrees (yaw\n"
    "                   about +y counter-clockwise from above, 0 looking along -z; pitch up)\n"
    "  --walk           --interactive: start walking, on the ground under the start camera\n"
    "  --record-input <f>  --interactive: write the session's input log, with a header naming\n"
    "                   the scene, the start camera, the tick rate, the map and this build\n"
    "  --replay-input <f>  fly a recorded session instead of the window's input: the same camera\n"
    "                   to the last bit, until the log ends (or --frames). In the window at its\n"
    "                   recorded pace, or offscreen (--offscreen, --benchmark, --marker-captures)\n"
    "                   at one frame per four ticks; --marker-captures draws every marker. Names\n"
    "                   its own scene unless --scene or --mesh is given; refuses a log recorded\n"
    "                   against another action map or another camera integration version\n"
    "  --game <module>  run a hot-reloadable game module (engine_game_module) from the session:\n"
    "                   implies --interactive; ticked every tick after the walker, rebuilt and\n"
    "                   swapped in while it runs, its HUD drawn, its result or error in the\n"
    "                   summary's interactive.game. A replay of a --game recording plays it again\n"
    "  --player <rig.glb>  stand a skinned character at the walker's feet as the actor `player`,\n"
    "                   scaled to view.walk.height x view.player.scale, its walk clip played\n"
    "                   while it walks, the first-person camera at its face\n"
    "                   (view.player.eye; V is third person); its numbers in the summary's\n"
    "                   interactive.player. Needs a session over a scene\n"
    "  --game-state <f> --game: restore the module's state from <f> at start when it exists, and\n"
    "                   save it there at exit, so a run can be left and resumed\n"
    "  --audio auto|off|null|<device>  --game: how its sound is heard: the default device in a\n"
    "                   window whatever it records (auto, the default; off offscreen), mute, the\n"
    "                   null backend, or a device by name. The module hears the same in each\n"
    "  --audio-out <f.wav>  --audio null: keep the render as a 32-bit float WAV\n"
    "  --on-end panel|quit  --game, in a live window: when the module ends the run, stay on a\n"
    "                   result panel (Enter or Esc quit, R starts a new run; the default for\n"
    "                   somebody at the window) or end the session as a replay does (the\n"
    "                   default for an injected session)\n"
    "  --report <f>     at exit, whether the run succeeded or not, write one JSON file a tester\n"
    "                   sends back: the summary line, the machine (adapter, driver, tier, OS,\n"
    "                   CPU baseline), frame times (median, p95, p99, worst), the walk, a\n"
    "                   --game module's result or error, and why the run ended\n"
    "  --startup-trace <f>  record the startup from the process's launch: stages with wall,\n"
    "                   CPU, bytes read and waits on every thread, the process sampled every\n"
    "                   20 ms, and the milestones up to nearby_stable; written to <f> as Chrome\n"
    "                   trace JSON (chrome://tracing, Perfetto) and summarized as the summary's\n"
    "                   \"startup\" block\n"
    "  --memory-report  where the process's commit is, at the first frame and at exit: the address\n"
    "                   space by kind, committed against resident, the owners the engine can name\n"
    "                   and the live blocks of 16 MiB or more by call stack; the summary's\n"
    "                   \"memory\" block and one log line each (apps.md, \"--memory-report\"); also once\n"
    "                   the scene is uploaded, before its host copy goes\n"
    "  --memory-report-floor-mib <n>  the report, its block logs down to n MiB (1 or more)\n"
    "  --no-loading-overlay  a window's load shows cleared frames, not its stage and bar (a\n"
    "                   --game module with game_loading draws its own either way)\n"
    "  --load-on-main   the window's load as it was before W79: every stage on the main thread,\n"
    "                   no messages pumped until the first frame (to measure the difference)\n"
    "  --test-slow-load <ms>  a test hook: the window's load sleeps <ms> on its load thread\n"
    "                   inside a stage of its own\n"
    "  --windowed       --replay-input: fly the replay in the window at its recorded pace even\n"
    "                   with --benchmark, which then writes a record per presented frame like a\n"
    "                   live session's: the fair before and after of a presentation change;\n"
    "                   --camera-path: fly the path in the window at its own speed in real time\n"
    "                   (a slow frame skips path frames rather than slowing the camera), with\n"
    "                   --benchmark's records per presented frame\n"
    "  --present <m>    the window's present mode: fifo (the default, with vsync), fifo-relaxed,\n"
    "                   mailbox, immediate or fifo-latest-ready, FIFO where the surface lacks it;\n"
    "                   --no-vsync is mailbox, else immediate\n"
    "  --present-max-hz <n>  the most presents a second a window makes when its display does\n"
    "                   not pace it (default view.present.max_hz, 120); 0 removes the ceiling,\n"
    "                   and a small window without one stops the whole desktop repainting\n"
    "  --present-bits <b>  a window's bits a colour channel: auto (the default) takes A2B10G10R10\n"
    "                   in the sRGB colour space where the surface offers it, else 8; 10 asks for\n"
    "                   it and says so when it is not offered; 8 takes 8. The renderer draws into\n"
    "                   the swapchain's own format, so the picture is quantized once, dithered at\n"
    "                   that depth; the summary's \"output\" block says what it got. A --capture of\n"
    "                   a 10-bit window is reduced to the 8-bit PNG through the same dither.\n"
    "                   Offscreen runs draw into 8 bits, as their PNGs are\n"
    "  --present-format <f>  auto, sdr8 or sdr10 (--present-bits auto, 8, 10), or HDR for E39:\n"
    "                   hdr10 (A2B10G10R10 in HDR10_ST2084, the PQ encode) or scrgb\n"
    "                   (R16G16B16A16Sfloat in EXTENDED_SRGB_LINEAR, linear, 1.0 = 80 nits); a\n"
    "                   surface that offers neither is refused, naming what it offers. Offscreen,\n"
    "                   hdr10 and scrgb draw into that format; linear (offscreen only) draws the\n"
    "                   exposed radiance before any curve into R16G16B16A16Sfloat. All three are\n"
    "                   captured as an .exr\n"
    "  --peak-nits <n>  an HDR picture's peak (default: what the display reports, else 1000)\n"
    "  --paper-white-nits <n>  where an HDR picture shows a diffuse white (default: Windows' SDR\n"
    "                   white level for the display, else 200)\n"
    "  --swapchain-images <n>  images to ask the window's swapchain for, 2..8 (default 3)\n"
    "  --frames-in-flight <n>  frames the window's loop records ahead of the GPU, 1..3 (default 2)\n"
    "  --borderless     a window with no title bar or border at the primary display's top-left\n"
    "                   corner: --width and --height of the display cover it exactly (not an\n"
    "                   exclusive fullscreen; the display mode never changes)\n"
    "  --fullscreen     start the window fullscreen on its display, without a mode change;\n"
    "                   Alt+Enter switches a window between fullscreen and windowed either way\n"
    "                   (the chord is the window's: the game never sees its Enter)\n"
    "  --pace <m>       when a window's frame samples its input: display (when the frame before\n"
    "                   it has reached the display, one refresh later, at most one frame queued),\n"
    "                   off (as soon as a frame slot and an image are free: the swapchain's own\n"
    "                   waits set the cadence), or auto (the default: display on a FIFO-family\n"
    "                   present mode, off on mailbox and immediate); docs/subsystems/apps.md\n"
    "  --no-present-timing  a window's --benchmark asks the driver for no display times, so its\n"
    "                   records carry no shown_ms or latency_ms (on NVIDIA's driver a chain that\n"
    "                   asks paces FIFO differently; this measures the one that does not)\n"
    "  --inject-input <f>  --interactive: push a log's keys and mouse motion into the window's own\n"
    "                   event queue at their ticks, as if typed, for a test or a smoke run with\n"
    "                   nobody at the keyboard; the real pointer is never taken\n"
    "  --input-map <f>  the action map to fly with (default: engine-view's own, the same as\n"
    "                   content/input-maps/engine-view.json)\n"
    "  --dump-action-map <f>  write the action map a session would fly with (--input-map's, or\n"
    "                   engine-view's own) and its hash to <f>, and exit: the file a game pins\n"
    "  --tunables <f>   load tunable values from a JSON object file (view.fly.* among them)\n"
    "  --tunable <s>    set tunables: \"view.fly.speed=20,view.fly.look=0.003\"; repeatable, the\n"
    "                   flags combine in order and a later value for a name wins\n"
    "  --log <spec>     log levels, e.g. \"info,gfx=debug\" (stderr shows warnings and up)\n"
    "  --shaders <m>    shader manifest (default: <exe dir>/../shaders/manifest.json when present);\n"
    "                   shaders recompile and reload when their .slang sources change\n"
    "exit codes: 0 ok, 1 error, 2 usage, 3 unavailable (no display, no device, no 64-bit\n"
    "            buffer atomics, or rt asked of a device that cannot trace), 4 the machine was\n"
    "            busy and --require-quiet refused to measure\n";
// clang-format on

constexpr int k_exit_error = 1;
constexpr int k_exit_usage = 2;
constexpr int k_exit_unavailable = 3;
// --require-quiet on a busy machine: the bench harness's own code (bench::k_exit_not_quiet), so a
// script tells "come back later" from a failure the same way for both.
constexpr int k_exit_busy = 4;
constexpr u32 k_frames_in_flight = 2;

// How a frame's streamed-world update treats the ring's budget (world_view.h's `Mode`, spelled here
// so the frame loops read the same with and without the world capability): a moving camera's frame,
// a capture from a camera the ring has not followed (the whole ring now), or a repeat's start
// (every tile dropped first, so each repeat begins from the same world).
enum class WorldStep : u8 { budgeted, complete, restart };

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
  // buffer, depth and normals, in `renderer::write_capture`'s files next to each PNG.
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
};

// The flags as the renderer's one description of a request (systems/renderer/request.h), which
// engine-host's `render.*` fields become too: everything below that turns them into a scene, the
// settings, a frame's clock and the moving ground goes through the renderer's functions, so the
// two hosts read one request one way.
renderer::RenderRequest request_of(const Options& options) {
  renderer::RenderRequest r;
  r.settings = options.settings;
  r.clock.time_of_day_h = options.time_of_day;
  r.clock.sun_rate = options.sun_rate;
  // The world's rate reaches the frames' clock; the settings' `time_rate` already carries it
  // (`settle_world_rate`), so `settings_for` is not asked to multiply it again.
  r.ground_time_s = options.ground_time_s;
  r.page_budget_pct = options.page_budget_pct;
  for (const std::string& entry : options.morph_requests)
    r.morph.push_back(entry);
  // The pose stage starts from the authored defaults itself (`--morph-animate`).
  r.morph_defaults = !options.morph_animate;
  return r;
}

// The offset `--time-of-day` puts on the sky's clock (FrameDesc::sky_time_s): the renderer's
// `frame_clock`, which `render.*`'s `clock` goes through too.
f64 sky_offset_s(const Options& options, const renderer::SceneData& scene) {
  return renderer::frame_clock(request_of(options).clock, scene).sky_start_s;
}
// The frames' clocks for a run (clocks.h): `frame_clock` with the world's rate.
renderer::FrameClock frames_clock(const Options& options, const renderer::SceneData& scene) {
  renderer::FrameClock clock = renderer::frame_clock(request_of(options).clock, scene);
  clock.world_rate = options.world_rate.value_or(1.0);
  if (!(clock.world_rate > 0.0)) clock.world_rate = 0.0;
  return clock;
}
// What the command line changes about a loaded scene for looking at it: `--sky-disc-scale` on a
// scene with a sky (scene.schema `Sky.disc_scale`; renderer.md, "The sky").
void look_overrides(const Options& options, renderer::SceneData& scene) {
  if (options.sky_disc_scale.has_value() && scene.sky.has_value())
    scene.sky->disc_scale = *options.sky_disc_scale;
  // `--exposure` and `--exposure-ev100` are a sky's (R239): with none, nothing; said once.
  static bool said = false;
  if (!said && !scene.sky.has_value() &&
      (options.settings.exposure_ev != 0.0f || options.settings.exposure_ev100.has_value())) {
    said = true;
    std::fprintf(stderr,
                 "engine-view: --exposure and --exposure-ev100 set a sky's exposure; this "
                 "scene has no sky, so they change nothing\n");
  }
}
// What a read scene file decides before its load: a streamed world's own instances get forms cut
// for this session's projection and LOD, and **a tile set's ground is drawn from its tiles** (T110;
// renderer.md, "The ground from the world's tiles"): its grid is a stand-in, 64 m facets drawn.
void read_rules(Options& options, renderer::SceneDesc& desc) {
  renderer::authored_rules(options.settings, options.height, renderer::Camera{}.fov_y,
                           desc.authored);
  if (desc.terrain.enabled && desc.terrain.tiles.has_value())
    options.settings.terrain_tiles = desc.terrain_tiles = true;
}
// **The world's rate, settled once** (renderer/clocks.h): the dunes' time-lapse rides the world
// clock, so the motion runs at `--time-rate` times the world's rate per real second. Called once
// every source of the two has been read (the flags, a replay's header, a restored game state).
void settle_world_rate(Options& options) {
  options.time_rate_base = options.settings.time_rate;
  const f64 world = options.world_rate.value_or(1.0);
  options.settings.time_rate = options.time_rate_base * (world > 0.0 ? world : 0.0);
}

bool next_value(int argc, char** argv, int& i, std::string_view flag, std::string& out) {
  if (i + 1 >= argc) {
    std::fprintf(stderr, "engine-view: %.*s needs a value\n", static_cast<int>(flag.size()),
                 flag.data());
    return false;
  }
  out = argv[++i];
  return true;
}

bool parse_u32(const std::string& text, u32& out) {
  char* end = nullptr;
  const unsigned long v = std::strtoul(text.c_str(), &end, 10);
  if (end == text.c_str() || *end != '\0' || v > 0xFFFFFFFFul) return false;
  out = static_cast<u32>(v);
  return true;
}

bool parse_f32(const std::string& text, f32& out) {
  char* end = nullptr;
  const double v = std::strtod(text.c_str(), &end);
  if (end == text.c_str() || *end != '\0' || !(v > 0.0) || v > 1.0e6) return false;
  out = static_cast<f32>(v);
  return true;
}

// The same, for the flags whose zero is meaningful: a flat surround has no yaw, and Panini at
// d = 0 is the rectilinear picture, which is the comparison the d parameter is measured against.
bool parse_f32_zero_ok(const std::string& text, f32& out) {
  char* end = nullptr;
  const double v = std::strtod(text.c_str(), &end);
  if (end == text.c_str() || *end != '\0' || !(v >= 0.0) || v > 1.0e6) return false;
  out = static_cast<f32>(v);
  return true;
}

// `count` numbers separated by commas, each within ±`limit` (so finite): `--start`'s position and
// angles, where a negative is as ordinary as a positive. Doubles, so a position 420 km out is the
// number typed and not the float32 three centimetres from it (ADR-0053).
bool parse_numbers(const std::string& text, f64* out, u32 count, f64 limit) {
  const char* at = text.c_str();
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

// ---- the animated world (animation.h; docs/subsystems/animation.md, "The app-side glue") ------
//
// The glue is animation.cpp's, which the windowed loop, the offscreen one and the reference path
// all call; these are the flags it reads.
#if ENGINE_VIEW_ANIMATION
using view::AnimatedScene;
using view::AnimationTicks;

view::AnimationOptions animation_options(const Options& options) {
  view::AnimationOptions out;
  out.animate = options.animate;
  out.clip = options.clip;
  out.speed = options.anim_speed;
  out.lod = options.anim_lod;
  out.lod_scale = options.anim_lod_scale;
  return out;
}
#endif

// The summaries' `sun`, `time_lapse` and a flight record's `terrain` blocks are the renderer's
// (request.h), which engine-host's `render.benchmark` reports from too; the day as the host keeps
// it, for them.
renderer::SunDayState day_state(const view::SunDay& day, const view::WorldDay& world) {
  return renderer::SunDayState{day.rate,   day.start_rate,   day.changes,   day.time_s,
                               world.rate, world.start_rate, world.changes, world.time_s};
}

// The ray tracing chain's block of the summary line (renderer::RtStats): what the per-frame
// structures hold room for now and at most, the budget as a capacity, what they would be sized for
// if they were sized by the scene, their bytes, the resizes, and the frames that wanted more than
// they held. `rt_bytes` beside it is the same `bytes`, kept under its old name.
JsonValue rt_summary(const renderer::RtStats& rt) {
  JsonValue out = JsonValue::object();
  out.set("capacity", rt.capacity);
  out.set("peak_capacity", rt.peak_capacity);
  out.set("limit", rt.limit);
  out.set("union_clusters", rt.union_clusters);
  out.set("bytes", rt.bytes);
  out.set("peak_bytes", rt.peak_bytes);
  out.set("built_last", rt.built);
  out.set("wanted_last", rt.wanted);
  out.set("peak_wanted", rt.peak_wanted);
  out.set("grows", rt.grows);
  out.set("shrinks", rt.shrinks);
  out.set("overflow_frames", rt.overflow_frames);
  out.set("dropped_instances", rt.dropped_instances);
  out.set("dropped_caster_instances", rt.dropped_caster_instances);
  out.set("caster_index_fallbacks", rt.caster_index_fallbacks);
  out.set("frame_estimate", rt.frame_estimate);
  out.set("bytes_per_cluster", rt.bytes_per_cluster);
  out.set("budget_mib", rt.budget_mib);
  out.set("budget_source", renderer::rt_budget_source_name(rt.budget_source));
  out.set("geometry_index_need", rt.geometry_index_max);  // compatibility with older reports
  out.set("geometry_index_max", rt.geometry_index_max);
  out.set("geometry_index_required", rt.geometry_index_required);
  out.set("geometry_index_limit", rt.geometry_index_limit);
  // Rigid forms' structures built once, and the instances and pairs that reference them now
  // (renderer.md, "Static structures for rigid forms").
  JsonValue fixed = JsonValue::object();
  fixed.set("forms", rt.static_forms);
  fixed.set("clusters", rt.static_clusters);
  fixed.set("bytes", rt.static_bytes);
  fixed.set("instances", rt.static_instances);
  fixed.set("pairs", rt.static_pairs);
  out.set("static", std::move(fixed));
  // The resident cluster structure cache (renderer.md, "The resident cluster structure cache";
  // R101): what it keeps and holds, the last frame's references and builds, and the run's.
  JsonValue cache = JsonValue::object();
  cache.set("meshes", rt.cache_meshes);
  cache.set("clusters", rt.cache_clusters);
  cache.set("slots", rt.cache_slots);
  cache.set("slot_bytes", rt.cache_slot_bytes);
  cache.set("bytes", rt.cache_bytes);
  cache.set("occupied", rt.cache_occupied);
  cache.set("references_last", rt.references);
  cache.set("references_wanted_last", rt.references_wanted);
  cache.set("peak_references_wanted", rt.peak_references_wanted);
  cache.set("reference_capacity", rt.reference_capacity);
  cache.set("reference_limit", rt.reference_limit);
  cache.set("bytes_per_reference", rt.bytes_per_reference);
  cache.set("misses_last", rt.cache_misses);
  cache.set("built_last", rt.cache_built);
  cache.set("built_total", rt.cache_built_total);
  cache.set("build_frames", rt.cache_build_frames);
  cache.set("overflow", rt.cache_overflow);
  cache.set("unbuilt_frames", rt.cache_unbuilt_frames);  // R174: frames outside the keep's promise
  cache.set("evictions", rt.cache_evictions);
  out.set("cache", std::move(cache));
  return out;
}

// The multi-view block of the summary line: what the layout is, and what each view cost. Built
// rather than formatted because it is an array of objects, and built while the renderer is still
// alive because the summary prints after it is gone. A single-view run still carries it, with one
// entry whose numbers are the totals beside it, so a script never has to special-case the shape.
JsonValue views_summary(const renderer::ViewSet& views, const renderer::Stats& stats) {
  JsonValue out = JsonValue::object();
  out.set("layout", renderer::view_layout_name(views.layout()));
  out.set("count", views.size());
  out.set("side_yaw_deg", static_cast<f64>(degrees(views.desc().surround.side_yaw)));
  out.set("panini_d", static_cast<f64>(views.resample() ? views.panini_d() : 0.0f));
  out.set("peripheral_lod", static_cast<f64>(views.desc().peripheral_lod));
  out.set("oversample", static_cast<f64>(views.oversample()));
  out.set("source_width", views.source_width());
  out.set("source_pixels", views.source_pixels());
  JsonValue list = JsonValue::array();
  const f64 timed = stats.timed();
  for (u32 v = 0; v < views.size(); ++v) {
    const renderer::ViewStats& s = stats.views[v];
    JsonValue entry = JsonValue::object();
    entry.set("x", s.x);
    entry.set("y", s.y);
    entry.set("width", s.width);
    entry.set("height", s.height);
    entry.set("source_width", s.source_width);
    entry.set("source_height", s.source_height);
    entry.set("lod_scale", static_cast<f64>(s.lod_scale));
    entry.set("shading_rate", s.shading_rate);
    entry.set("visible_hw", s.visible_hw);
    entry.set("visible_pass2", s.visible_pass2);
    entry.set("visible_sw", s.visible_sw);
    entry.set("visible_pairs", s.visible_pairs());
    entry.set("shadow_casters", s.shadow_casters);
    JsonValue ms = JsonValue::object();
    ms.set("cull", s.gpu_cull / timed);
    ms.set("hw", s.gpu_hw / timed);
    ms.set("sw", s.gpu_sw / timed);
    ms.set("hiz", s.gpu_hiz / timed);
    ms.set("resolve", s.gpu_resolve / timed);
    ms.set("deform", s.gpu_deform / timed);
    ms.set("trace", s.gpu_trace / timed);
    ms.set("total", s.gpu_sum() / timed);
    entry.set("gpu_ms", std::move(ms));
    list.push_back(std::move(entry));
  }
  out.set("per_view", std::move(list));
  return out;
}

// The geometry residency block (04 §4.9). Always present, so a script never has to test for it:
// `pages_total` is 0 for a run that did not stream, which is what says the rest means nothing.
JsonValue streaming_summary(const renderer::StreamStats& s) {
  JsonValue out = JsonValue::object();
  out.set("pages_total", s.pages_total);
  out.set("pages_resident", s.pages_resident);
  out.set("pages_pinned", s.pages_pinned);
  out.set("page_slots", s.page_slots);
  out.set("pending", s.pending);
  out.set("requests", s.requests);
  out.set("uploads", s.uploads);
  out.set("uploads_bytes", s.uploads_bytes);
  out.set("evictions", s.evictions);
  out.set("stale", s.stale);
  out.set("overflows", s.overflows);
  out.set("frames_to_converge", s.frames_to_converge);
  out.set("resident_bytes", s.resident_bytes);
  out.set("page_bytes", s.page_bytes);
  out.set("budget_bytes", s.budget_bytes);
  // Where the payloads came from and what that cost. `source` is "file" or "host"; the three
  // counters are zero for "host", where the bytes were already in the process.
  out.set("source", std::string(s.from_file ? "file" : "host"));
  out.set("file_reads", s.file_reads);
  out.set("file_bytes", s.file_bytes);
  out.set("host_bytes_freed", s.host_bytes_freed);
  out.set("load_waits", s.load_waits);
  // The pool's own page count beside the manager's `pages_resident`, and the loads given up so the
  // walk's head could start its read (renderer.md, "Admission never waits on a read it cannot
  // start"). A pool that stops short of the manager while `pending` grows is a stall.
  out.set("pool_pages", s.pool_pages);
  out.set("steals", s.steals);
  return out;
}

// Progress on stderr, because stdout is the summary line a script reads. One line rewritten in
// place when stderr is a console, one line per batch when it is a file or a pipe.
bool reference_progress(u32 done, u32 total, void*) {
  std::fprintf(stderr, "\rengine-view: reference %u/%u samples", done, total);
  if (done == total) std::fputc('\n', stderr);
  std::fflush(stderr);
  return true;
}

// `--report` (report.h): what the run fills as it goes and `main` writes at exit, whichever way the
// run ended. One per process, so the two refusals below can note the first failure in it without
// every caller passing it along.
view::RunReport g_report;
i64 g_main_ns = 0;  // when `main` began, on the startup trace's clock

// printf into a string: the windowed summary is formatted once and both printed and kept for the
// report, so the report holds the same bytes the console got.
#if defined(__GNUC__) || defined(__clang__)
__attribute__((format(printf, 1, 2)))
#endif
std::string format_text(const char* format, ...) {
  va_list args;
  va_start(args, format);
  va_list again;
  va_copy(again, args);
  const int n = std::vsnprintf(nullptr, 0, format, args);
  va_end(args);
  std::string out;
  if (n > 0) {
    out.resize(static_cast<usize>(n) + 1);
    (void)std::vsnprintf(out.data(), out.size(), format, again);
    out.resize(static_cast<usize>(n));
  }
  va_end(again);
  return out;
}

void note_failure(const std::string& line) {
  if (g_report.error.empty()) g_report.error = line;
}

// ---- the participating medium (brief-volumetrics: systems/volumetrics, roadmap R47 and W45) -----
//
// One frame pass the scene's `medium` block asks for (renderer.md, "Frame passes"), registered on
// the renderer once it is made, unless `--no-medium`; it unregisters itself before the renderer
// goes. A build without the capability draws none and says so, and refuses `--medium-debug`.
struct ViewMedium {
#if ENGINE_VIEW_VOLUMETRICS
  volumetrics::MediumPass pass;
#endif
  bool named = false;  // the scene has a medium block
};

bool start_medium(ViewMedium& medium, const gfx::Device& device, renderer::SceneRenderer& view,
                  const renderer::SceneData& scene, const Options& options, std::string& error) {
  medium.named = !scene.medium.is_null();
#if ENGINE_VIEW_VOLUMETRICS
  volumetrics::MediumOptions medium_options;
  if (!options.medium_debug.empty() &&
      !volumetrics::parse_medium_debug(options.medium_debug, medium_options.debug)) {
    error = "--medium-debug expects froxels, plumes or clouds";
    return false;
  }
  if (!medium.named || options.no_medium) return true;
  volumetrics::MediumDesc desc;
  bool present = false;
  if (!volumetrics::read_medium(scene.medium, desc, present, &error)) return false;
  return medium.pass.create(device, view, scene, desc, medium_options, &error);
#else
  (void)device;
  (void)view;
  if (!options.medium_debug.empty()) {
    error = "--medium-debug: this build has no medium (ENGINE_WITH_VOLUMETRICS is off)";
    return false;
  }
  if (medium.named && !options.no_medium) {
    ENGINE_LOG_WARN(log_view, "the scene names a medium this build has no capability to draw",
                    log::field("switch", "ENGINE_WITH_VOLUMETRICS"));
  }
  return true;
#endif
}

// ---- the collision debug draw (P62; scene_collision.md, "Seeing the collision")
// ------------------
//
// Its own consumer round the frame's eye (or the walker's feet), keeping its shapes, and the frame
// pass that draws it; unregistered before the renderer goes. A build without the walker's collision
// refuses the flag.
struct ViewCollisionDraw {
#if ENGINE_VIEW_WALK_PHYSICS
  std::unique_ptr<renderer::TerrainSampler> sampler;
  scene_collision::CollisionView view;
  scene_collision::CollisionDraw draw;
#endif
};

bool start_collision_draw(ViewCollisionDraw& out, const gfx::Device& device,
                          renderer::SceneRenderer& view, const renderer::SceneData& scene,
                          const Options& options, std::string& error,
                          const scene_collision::ProxySource* proxies) {
  if (!options.collision_draw) return true;
#if ENGINE_VIEW_WALK_PHYSICS
  const scene_gen::GroundProvider* ground = nullptr;
  if (scene.terrain.enabled) {
    out.sampler = std::make_unique<renderer::TerrainSampler>(scene.terrain);
    if (out.sampler->ok()) ground = &out.sampler->provider();
  }
  const f32 tile = scene.world.enabled ? scene.world.tile_size : 32.0f;
  const f32 ring = scene_collision::radius_tunable();
  const f32 radius_m =
      options.collision_draw_radius > 0.0f ? options.collision_draw_radius : ring * tile;
  scene_collision::Config config = scene_collision::config_from_tunables(tile);
  if (!out.view.create(scene, ground, config, std::max(ring, radius_m / tile + 0.5f), &error,
                       nullptr, proxies))
    return false;
  scene_collision::DrawOptions draw;
  draw.radius_m = radius_m;
  if (!out.draw.create(device, view, draw, &error)) return false;
  out.draw.follow_eye(&out.view);
  return true;
#else
  (void)out;
  (void)device;
  (void)view;
  (void)scene;
  (void)proxies;
  error = "--collision-draw: this build has no collision (ENGINE_WITH_SCENE_COLLISION is off)";
  return false;
#endif
}

// **The frame's wind** (W151; wind_controls.h): the record's `wind` (null while the live wind is
// unset), and the scene's own wind at the frame as the base the session's first key steps from.
std::optional<scene::FrameWind> frame_wind(view::FlySession& session,
                                           const renderer::SceneRenderer& renderer) {
  const renderer::GpuScene::WindStats& w = renderer.scene().wind_stats();
  session.wind().set_base(w.scene_mean_m_s, w.scene_to_deg);
  if (!w.live.set) return std::nullopt;
  scene::FrameWind out;
  out.mean_m_s = w.live.mean_m_s;
  out.to_deg = w.live.to_deg;
  out.gust = w.live.gust;
  out.speed_m_s = w.speed_m_s;
  out.trees_m_s = w.trees_m_s;
  out.sea_height_m = w.sea_height_m;
  out.sea_period_s = w.sea_period_s;
  return out;
}

// The summary's `flora` block (renderer.md, "Streamed trees sway"): null when no tree sways and no
// tail can bring one.
JsonValue flora_summary(const renderer::GpuScene& scene) {
  if (!scene.flora() && !scene.flora_tail()) return JsonValue{};
  const renderer::GpuScene::FloraStats& f = scene.flora_stats();
  JsonValue out = JsonValue::object();
  out.set("instances", JsonValue(static_cast<u64>(f.instances)));
  out.set("tail_instances", JsonValue(static_cast<u64>(f.tail_instances)));
  out.set("parts", JsonValue(static_cast<u64>(f.parts)));
  out.set("chunks", JsonValue(static_cast<u64>(f.chunks)));
  out.set("workers", JsonValue(static_cast<u64>(f.workers)));
  out.set("tail", JsonValue(scene.flora_tail()));
  out.set("tail_records", JsonValue(static_cast<u64>(f.tail_records)));
  out.set("tail_repurposed", JsonValue(f.tail_repurposed));
  out.set("tail_bytes", JsonValue(f.tail_bytes));
  out.set("still_slots", JsonValue(static_cast<u64>(f.still_slots)));  // W154-2: the far ring leans
  out.set("still_writes", JsonValue(f.still_writes));
  // The field kind and the caster policy (renderer.md, "The field kind", "The caster policy").
  out.set("field_meshes", JsonValue(static_cast<u64>(f.field_meshes)));
  out.set("field_instances", JsonValue(static_cast<u64>(f.field_instances)));
  out.set("casters_nearest", JsonValue(static_cast<u64>(f.casters_nearest)));
  out.set("casters_rest", JsonValue(static_cast<u64>(f.casters_rest)));
  out.set("untraced", JsonValue(static_cast<u64>(f.untraced)));
  out.set("pose_table_bytes", JsonValue(f.pose_table_bytes));
  out.set("tail_refused", JsonValue(f.tail_refused));
  // The tail's budget's withholds (R137; renderer.md, "A commit past the tail's budget withholds
  // its farthest tiles"): the last commit's, the commits that withheld any, and the budget.
  out.set("tail_withheld_tiles", JsonValue(static_cast<u64>(f.tail_withheld_tiles)));
  out.set("tail_withheld_instances", JsonValue(static_cast<u64>(f.tail_withheld_instances)));
  out.set("tail_withholding_commits", JsonValue(f.tail_withholding_commits));
  out.set("tail_budget_bytes", JsonValue(f.tail_budget_bytes));
  out.set("tail_budget_source", JsonValue(std::string(f.tail_budget_source)));
  out.set("tail_bound_bytes", JsonValue(f.tail_bound_bytes));
  const f64 frames = static_cast<f64>(f.posed_frames);
  out.set("pose_ms_mean",
          JsonValue(f.posed_frames > 0 ? static_cast<f64>(f.pose_ns_sum) / frames / 1.0e6 : 0.0));
  out.set("pose_ms_max", JsonValue(static_cast<f64>(f.pose_ns_max) / 1.0e6));
  out.set("posed_frames", JsonValue(f.posed_frames));
  return out;
}

// The summary's `medium` block: null for a scene that names none.
JsonValue medium_summary(const ViewMedium& medium, const renderer::Stats& stats) {
  if (!medium.named) return JsonValue{};
  JsonValue out = JsonValue::object();
#if ENGINE_VIEW_VOLUMETRICS
  out.set("built", true);
  out.set("drawn", medium.pass.valid());
  if (medium.pass.valid()) {
    const volumetrics::MediumStats& s = medium.pass.stats();
    out.set("visibility_m", static_cast<f64>(stats.visibility_m));
    JsonValue grid = JsonValue::array();
    grid.push_back(JsonValue(s.froxels_x));
    grid.push_back(JsonValue(s.froxels_y));
    grid.push_back(JsonValue(s.froxels_z));
    out.set("froxels", std::move(grid));
    out.set("near_m", static_cast<f64>(s.near_m));
    out.set("far_m", static_cast<f64>(s.far_m));
    out.set("eye_height_m", static_cast<f64>(s.eye_height_m));
    out.set("dust_extinction_per_m", static_cast<f64>(s.dust_extinction_per_m));
    out.set("dust_height_m", static_cast<f64>(s.dust_height_m));
    JsonValue wind = JsonValue::object();
    wind.set("strength", static_cast<f64>(s.wind.strength));
    wind.set("speed_mps", static_cast<f64>(s.wind.speed_mps));
    wind.set("storm", s.wind.storm);
    out.set("wind", std::move(wind));
    out.set("gpu_ms", stats.frame_passes_ms());
  }
#else
  (void)stats;
  out.set("built", false);
#endif
  return out;
}

int fail(const char* what, const std::string& error) {
  std::fprintf(stderr, "engine-view: %s: %s\n", what, error.c_str());
  note_failure(std::string(what) + ": " + error);
  return k_exit_error;
}

int unavailable(const char* what, const std::string& error) {
  std::fprintf(stderr, "engine-view: unavailable: %s%s%s\n", what, error.empty() ? "" : ": ",
               error.c_str());
  note_failure(std::string("unavailable: ") + what + (error.empty() ? "" : ": ") + error);
  return k_exit_unavailable;
}

// The session's graphics for a `--game` module (ABI 4's `graphics_state`), below the game's
// globals.
void note_game_graphics(const gfx::Device& device, const renderer::ResolvedSettings& resolved,
                        u32 width, u32 height);

// The device's half of the report's `machine` block, once a device exists.
void report_device(const gfx::Device& device, const renderer::ResolvedSettings& resolved, u32 width,
                   u32 height) {
  const gfx::AdapterInfo& a = device.adapter();
  g_report.have_device = true;
  g_report.adapter = a.name;
  g_report.driver = a.driver_name + (a.driver_info.empty() ? "" : " " + a.driver_info);
  g_report.vulkan = a.api_version;
  g_report.tier = a.verdict.tier;
  g_report.raster = renderer::raster_name(resolved.settings.raster);
  g_report.shadows = renderer::resolved_shadow_name(resolved);
  g_report.resolve_diagnose = renderer::resolve_diagnose_of(resolved);  // R283
  g_report.width = width;
  g_report.height = height;
  note_game_graphics(device, resolved, width, height);
}

// **The walker's doors drawn** (walk.h `flush_leaves`; scene_collision.md, "What is drawn swings
// with what collides"): the session's walker, whose turned doors' leaves go to the renderer between
// frames, beside the game's props. Null without a walker, and again when the run's walker goes
// (`WalkerScope`, declared just after it, as `GameActorsScope` clears `g_actors`).
view::Walker* g_walker = nullptr;
bool flush_walker_leaves(renderer::SceneRenderer& renderer, std::string* error) {
  return g_walker == nullptr || g_walker->flush_leaves(renderer, error);
}
struct WalkerScope {
  ~WalkerScope() { g_walker = nullptr; }
};

// ---- --game: the session's game module (game_runner.h) ---------------------------------------
// One per process, like the report: started in `main` before any device (so a module the host
// refuses is refused at once, in the host's words), hung on whichever session the run flies, polled
// between frames, and finished — its state saved, its block in the summary and the report — when
// the session ends.
#if ENGINE_VIEW_GAME
view::GameRunner* g_game = nullptr;

// Hooks the game onto a session about to start: the observer that ticks it after the walker, and
// the clocks as the session runs them (the sky's offset, the day's rate, the scene's epoch, the
// world's rate). With no module, the world's sound alone is the observer (S112-2).
void attach_game(view::FlySession& session, f64 sun_offset_s, f64 sun_rate, f64 world_rate,
                 const renderer::SceneData& scene, view::Walker& walker) {
  if (g_game == nullptr) {
    view::attach_solo_session(session, sun_offset_s, sun_rate, world_rate);  // heard (S112-2)
    return;
  }
  session.set_tick_observer(&view::GameRunner::observe, g_game);
  g_game->set_session(&session);  // the walker's services act on this session (fly_camera.h)
  g_game->set_clock(sun_offset_s, sun_rate, renderer::scene_epoch_s(scene), world_rate,
                    renderer::scene_clock_start_s(scene));
  g_game->attach_sound(scene);  // the crowns the session's sound hears (S112)
  if (g_game->props().declared()) walker.set_props(&view::GameProps::walk_props, &g_game->props());
  walker.set_door_service(&view::GameRunner::walk_door_ask, g_game);  // props P45, doors S91
  // `ground_height` (ABI 5) is the walker's own ground: none without a terrain.
  if (walker.available()) {
    g_game->set_ground(
        [](void* user, f64 x, f64 z, f64& out) {
          return static_cast<view::Walker*>(user)->ground_height(x, z, out);
        },
        &walker);
  }
}
#if ENGINE_VIEW_ANIMATION
// **The actors a game moves** (animation.h `GameActors`; apps.md "Actors"): bound to the animated
// world once its entities exist, the state file's (or the recording's) actors put back before the
// first tick, and hooked round the world's step. A scene that names none, or a run without a game,
// binds nothing and costs nothing. `g_actors` is the table the frames flush moves from.
view::GameActors* g_actors = nullptr;
// **The player's body** (player.h; apps.md "The player's body"): `--player`'s rig, measured before
// any device, appended to the scene's whole read before the load, bound with the actors — with a
// game or without one — and stood on the walker every tick. Null without `--player`.
view::PlayerBody* g_player = nullptr;
WorldPos g_player_start{};  // where it stands until the walker first does: under the start camera
// Before `prepare_animation`: the body at the end of the whole read, and its index given to the
// game's declared `player` (declared, with its fixed handle, before the module loaded).
void append_player(renderer::SceneDesc& desc) {
  if (g_player == nullptr) return;
  g_player->append(desc, g_player_start);
  if (g_game != nullptr) {
    Vector<view::DeclaredActor> declared = g_game->declared_actors();
    for (view::DeclaredActor& a : declared) {
      if (a.instance == view::k_player_actor) a.read = g_player->read_index();
    }
    g_game->declare_actors(declared);
  }
}
// After the game's tick observer and before the animation world's: the body stands before the
// module's tick, and the world steps after both.
void chain_player(view::FlySession& session) {
  if (g_player != nullptr) g_player->chain(session);
}
// `view.camera.boom_m` and `view.camera.boom_height_m`, read once at the first third-person frame
// (after the command line's `--tunable`s), never per frame.
view::FlyBoom third_person_boom() {
  static const view::FlyBoom boom = view::fly_boom_from_tunables();
  return boom;
}
// **What the boom's cast did** (P14; apps.md "Third person"), for the summary's
// `interactive.camera.boom`: the casts, how many pulled the boom in, their wall time, and the last
// camera drawn on it — and each marker capture's — with the boom's length then. Counters only.
struct BoomStats {
  u64 casts = 0;
  u64 pulled = 0;
  i64 cast_ns = 0;
  i64 max_cast_ns = 0;
  f32 shortest_m = -1.0f;
  bool have_last = false;
  WorldPos last{};
  f32 last_m = 0.0f;
  struct Marker {
    u64 tick = 0;
    WorldPos camera{};
    f32 length_m = 0.0f;
  };
  Vector<Marker> markers;
};
BoomStats g_boom;
void note_boom(const view::FlyBoom& boom, f32 full, i64 cast_ns, const renderer::Camera& camera,
               u64 marker_tick) {
  ++g_boom.casts;
  if (boom.back_m < full) ++g_boom.pulled;
  g_boom.cast_ns += cast_ns;
  if (cast_ns > g_boom.max_cast_ns) g_boom.max_cast_ns = cast_ns;
  if (g_boom.shortest_m < 0.0f || boom.back_m < g_boom.shortest_m) g_boom.shortest_m = boom.back_m;
  if (marker_tick != ~u64{0}) {
    if (g_boom.markers.size() < 64)
      g_boom.markers.push_back(BoomStats::Marker{marker_tick, camera.position, boom.back_m});
    return;  // a capture after the run, not the last frame's camera
  }
  g_boom.have_last = true;
  g_boom.last = camera.position;
  g_boom.last_m = boom.back_m;
}
JsonValue boom_json(const view::FlySession& session) {
  const view::FlyBoom boom = third_person_boom();
  const auto point = [](const WorldPos& p) {
    JsonValue a = JsonValue::array();
    a.push_back(p.x);
    a.push_back(p.y);
    a.push_back(p.z);
    return a;
  };
  JsonValue out = JsonValue::object();
  out.set("collision", boom.pull ? "pull" : "off");
  out.set("cast", session.walker() != nullptr ? session.walker()->collision() : "none");
  out.set("radius_m", static_cast<f64>(boom.radius_m));
  out.set("min_m", static_cast<f64>(boom.min_m));
  out.set("casts", g_boom.casts);
  out.set("pulled", g_boom.pulled);
  out.set("cast_us_mean", g_boom.casts > 0 ? static_cast<f64>(g_boom.cast_ns) / 1.0e3 /
                                                 static_cast<f64>(g_boom.casts)
                                           : 0.0);
  out.set("cast_us_max", static_cast<f64>(g_boom.max_cast_ns) / 1.0e3);
  if (g_boom.shortest_m >= 0.0f) out.set("shortest_m", static_cast<f64>(g_boom.shortest_m));
  if (g_boom.have_last) {
    out.set("last", point(g_boom.last));
    out.set("last_m", static_cast<f64>(g_boom.last_m));
  }
  JsonValue markers = JsonValue::array();
  for (const BoomStats::Marker& m : g_boom.markers) {
    JsonValue o = JsonValue::object();
    o.set("tick", m.tick);
    o.set("position", point(m.camera));
    o.set("length_m", static_cast<f64>(m.length_m));
    markers.push_back(std::move(o));
  }
  out.set("markers", std::move(markers));
  return out;
}
// **The frame's camera with a body worn** (P58; apps.md "The eye at the face"): under
// `view.player.eye=face`, while the session walks, the eye at the face carried by the posed head
// (which also sets the head-look layer the frame draws), from `drawn` — the state this frame draws,
// a tick's or a live frame's interpolation; otherwise `walker_camera`, the session's own. The
// session's state, its trajectory and its hash are never touched: this is the drawn camera alone.
renderer::Camera player_camera(const view::FlySession& session, const view::FlyState& drawn,
                               const renderer::Camera& walker_camera, bool third,
                               u64 marker_tick = ~u64{0}) {
  const bool walking = session.walking();
  // The head's collapse follows the frame's mode before the camera is built (P53).
  if (g_player != nullptr) g_player->set_third_person(third && walking);
  if (!walking) return walker_camera;
  const view::SessionHeader& header = session.header();
  // **The orbit mode's look** (P14): the camera's yaw in place of the body's heading. Handed to the
  // body's head-look layer as it is, whose yaw relative to the body is zero (player.cpp): so the
  // head looks the way the body walks, at the camera's pitch, and never turns round to the camera.
  const view::FlyState look = session.view_state(drawn);
  if (third) {
    // **Third person** (P53; apps.md "Third person"): the walker's eye moved back along the look,
    // and under `view.camera.collision=pull` (P14) pulled in to what stands behind it. With a body
    // worn it also sets the head-look layer and draws the head whole; without one it is the camera
    // alone.
    view::FlyBoom boom = third_person_boom();
    const i64 cast_started = time::monotonic_ns();
    const f32 full = boom.back_m;
    boom.back_m = view::fly_boom_length(look, boom, session.walker());
    const i64 cast_ns = time::monotonic_ns() - cast_started;
    renderer::Camera behind;
    if (g_player == nullptr || !g_player->boom_camera(look, session.eye_height(), boom,
                                                      header.fov_y, header.znear, behind)) {
      behind = view::fly_boom_view(look, boom, header.fov_y, header.znear);
    } else if (marker_tick != ~u64{0}) {
      g_player->note_marker(marker_tick);
    }
    note_boom(boom, full, cast_ns, behind, marker_tick);
    return behind;
  }
  renderer::Camera face;
  if (g_player == nullptr ||
      !g_player->face_camera(look, session.eye_height(), header.fov_y, header.znear, face))
    return session.orbit() ? view::fly_view(look, header.fov_y, header.znear) : walker_camera;
  if (marker_tick != ~u64{0}) g_player->note_marker(marker_tick);
  return face;
}
bool attach_game_actors(view::GameActors& actors, view::AnimatedScene* animated,
                        view::AnimationTicks& ticks, const renderer::SceneDesc& desc, u32 tick_hz,
                        std::string& error) {
  const bool game = g_game != nullptr && !g_game->declared_actors().empty();
  if (animated == nullptr || (!game && g_player == nullptr)) return true;
  // With a game the player is one of its declared actors; without one, the only one.
  Vector<view::DeclaredActor> alone;
  if (!game) alone.push_back(g_player->declared());
  if (!actors.bind(*animated, desc, game ? g_game->declared_actors() : alone, tick_hz, error))
    return false;
  if (game) {
    if (const JsonValue* restored = g_game->restored_actors(); restored != nullptr) {
      if (!actors.restore(*restored, error)) return false;
    }
  }
  actors.hook(ticks);
  if (game) g_game->set_actors(&actors);
  g_actors = &actors;
  if (g_player != nullptr && !g_player->bind(*animated, actors, error)) return false;
  return true;
}
// Whatever way a run's loop ends, the table it bound goes with it.
struct GameActorsScope {
  ~GameActorsScope() {
    if (g_game != nullptr) g_game->set_actors(nullptr);
    g_actors = nullptr;
  }
};
#else
void append_player(renderer::SceneDesc&) {}
void chain_player(view::FlySession&) {}
renderer::Camera player_camera(const view::FlySession&, const view::FlyState&,
                               const renderer::Camera& walker_camera, bool, u64 = ~u64{0}) {
  return walker_camera;
}
#endif
// Between frames: a rebuilt module swapped in with its state carried (hotload's poll).
void poll_game() {
  if (g_game != nullptr) (void)g_game->poll();
}
bool game_over() { return g_game != nullptr && g_game->ended(); }
// **The graphics a module reads** (ABI 4, game_runner.h `set_graphics`): the resolved settings by
// name, and the reasons the device made them what they are — derived here from the device's
// features and the resolved flags, since `resolve_settings` logs its overrides rather than keeping
// them (renderer.md, "A picture does not depend"): a vertex path on a device with no mesh shaders,
// cascaded maps on one with no ray queries, casters off under traced shadows. The present mode is
// the one asked for (`g_game_present`; the swapchain's own is the summary's `presentation`), and
// the display is filled in by the first frame's overlay hook, which has the renderer.
std::string g_game_present = "offscreen";
void note_game_graphics(const gfx::Device& device, const renderer::ResolvedSettings& resolved,
                        u32 width, u32 height) {
  if (g_game == nullptr) return;
  hotload::GraphicsState s;
  const auto copy = [](char (&to)[24], std::string_view from) {
    const usize n = from.size() < 23 ? from.size() : 23;
    std::memcpy(to, from.data(), n);
    to[n] = '\0';
  };
  copy(s.raster, renderer::raster_name(resolved.settings.raster));
  copy(s.shadows, renderer::resolved_shadow_name(resolved));
  copy(s.present, g_game_present);
  copy(s.display, "sdr");
  copy(s.tier, device.adapter().verdict.tier);
  s.width = width;
  s.height = height;
  s.ray_tracing = resolved.rt_chain ? 1u : 0u;
  const gfx::DeviceFeatures& f = device.features();
  const bool rays = f.ray_query && f.acceleration_structure;
  const auto reason = [&](const char* text) {
    if (s.reason_count >= 4) return;
    std::snprintf(s.reasons[s.reason_count++], sizeof(s.reasons[0]), "%s", text);
  };
  if (resolved.vertex_path && !f.mesh_shader)
    reason("raster: no mesh shaders on this device; the vertex-shader baseline tier draws");
  if (resolved.csm && !resolved.shadows && !rays)
    reason("shadows: no ray queries on this device; the sun's cascaded shadow maps instead");
  if (resolved.shadows && !resolved.casters)
    reason("shadows: back faces cast no shadow (cones off, or templates that cannot mark them)");
  g_game->set_graphics(s, rays, false);
}
// The loaded scene and the game's props (game_props.h): the props' meshes, and the scene made
// dynamic so the renderer takes the props as a tail — **only when the scene lists props**, so a
// scene with none stays exactly the scene it was (its frame loop allocates nothing, and the
// budgets flown over it hold). Before `resolve_settings` and the GPU scene, which read `dynamic`.
bool attach_game_scene(renderer::SceneData& scene, std::string& error) {
  if (g_game == nullptr) return true;
  if (!g_game->props().attach(scene, &error)) return false;
  if (g_game->props().declared()) scene.dynamic = true;
  return true;
}
// **An actor is never streamed** (game_props.h `keep_actors`; renderer.md): the game's declared
// actors kept in the loaded prefix of a streamed world. Before `renderer::load_scene`; nothing for
// a run without a game or a scene that names no actor.
void keep_game_actors(renderer::SceneDesc& desc) {
  if (g_game != nullptr && !g_game->declared_actors().empty())
    view::keep_actors(g_game->declared_actors(), desc);
}
// The game's props to the renderer, on a frame a prop changed and on no other: through the
// streamed world's hand-over where there is one (`World` is `view::ViewWorld`), so the tiles'
// blocks and the game's go over as one tail; otherwise the props are the whole tail, one block.
template <class World>
bool hand_over_game_props([[maybe_unused]] World* world, renderer::SceneRenderer& renderer,
                          std::string* error) {
  if (!flush_walker_leaves(renderer, error)) return false;
#if ENGINE_VIEW_ANIMATION
  // The actors moved since the last frame, in one write of the instance table (animation.h).
  if (g_actors != nullptr && !g_actors->flush(renderer, error)) return false;
#endif
  if (g_game == nullptr || !g_game->props().changed()) return true;
  view::GameProps& props = g_game->props();
  bool ok = false;
  bool via_world = false;
  if constexpr (!std::is_same_v<World, void>) {
    if (world != nullptr && world->valid()) {
      via_world = true;
      ok = world->hand_over_now(error);
    }
  }
  if (!via_world) {
    const Vector<renderer::SceneInstance>& tail = props.tail();
    const renderer::DynamicBlock block{view::k_game_block_key, 0, static_cast<u32>(tail.size())};
    ok = renderer.set_dynamic_instances(
        std::span<const renderer::SceneInstance>(tail.data(), tail.size()),
        std::span<const renderer::DynamicBlock>(&block, tail.empty() ? 0u : 1u), error);
  }
  if (ok) props.handed();
  return ok;
}

bool game_failed() { return g_game != nullptr && g_game->failed(); }
// **The run's end, seen** (apps.md "--game", "Ending"; roadmap P44). A live window whose module
// called `end_run` stays on a result panel — the HUD's last lines, the result's fields, the keys —
// for as long as the tester likes: the session keeps ticking (the camera is theirs, the sky's
// clock runs on), the module is not ticked again, and Enter or Escape ends the session as a closed
// window does, with the report's reason `end_run`, while R starts a new run. `g_hud_end_panel` is
// whether this session does that (the windowed loop decides from `--on-end`); a replay, an
// injected session and an offscreen run end at `end_run` as they did.
bool g_hud_end_panel = false;
const JsonValue* game_result_panel() {
  if (!g_hud_end_panel || g_game == nullptr || !g_game->ended() || g_game->failed()) return nullptr;
  return &g_game->result();
}
void game_new_run() {
  if (g_game == nullptr || !g_game->new_run()) return;
  std::fprintf(stderr, "engine-view: game: run %u started (the state at its defaults)\n",
               g_game->runs());
}
// **A `--game` session's frames are drawn on the runner's clocks** (game_runner.h `sun_time_s`,
// `world_time_s`; renderer.md "One world clock, and the day's length"; roadmap P44, R88): the day
// and the world as the ticks stepped them, at the rates the keys had set by each tick, copied into
// the host's `SunDay` and `WorldDay` — so the frame's `sky_time_s` and `world_time_s`, the title's
// rates and the summary's `sun` block come from one place, in the window, in an offscreen replay
// and in a `--capture`. False, and both untouched, without a game: a session without `--game` draws
// from the window's own clocks or the frame index.
bool game_clock(view::SunDay& sun, view::WorldDay& world) {
  if (g_game == nullptr || !g_game->started()) return false;
  sun.time_s = g_game->day_s();
  sun.rate = g_game->sun_rate();
  sun.changes = g_game->rate_changes();
  world.time_s = g_game->world_time_s();
  world.rate = g_game->world_rate();
  world.start_rate = g_game->world_start_rate();
  world.changes = g_game->world_rate_changes();
  return true;
}
JsonValue game_hud_elements();  // below, beside the HUD's overlay
// At the session's end: the state saved, the report's block and reason, the failure said.
void finish_game() {
  if (g_game == nullptr || !g_game->started()) return;
  std::string error;
  if (!g_game->finish(&error)) std::fprintf(stderr, "engine-view: game: %s\n", error.c_str());
  g_report.game = g_game->summary_json();
  // Every HUD element's last state and where the last frame drew it (apps.md "--report"), so a
  // game's test asserts where its prompt stood.
  g_report.game.set("hud_elements", game_hud_elements());
  if (g_game->failed()) {
    std::fprintf(stderr, "engine-view: game: %s\n", g_game->error().c_str());
    g_report.reason = "game_error";
    note_failure("game: " + g_game->error());
  } else if (g_game->ended()) {
    g_report.reason = "end_run";
  }
}
// The HUD the game said on its last tick, as this frame's overlay (game_hud.h): null — no overlay,
// nothing drawn — without a game or with nothing said. On an HDR target the renderer composites it
// at paper white before the output encode (renderer.md, "The overlay"; roadmap P49).
view::GameHudOverlay* g_hud = nullptr;
renderer::OverlayDrawData g_hud_data;
// The display's scale under the window (1.5 at 150 %), which sizes the HUD's font with the
// picture's height (game_hud.h `hud_font_px`); 1 offscreen, and set by the windowed loop.
f32 g_hud_display_scale = 1.0f;
void set_hud_display_scale(f32 scale) { g_hud_display_scale = scale > 0.0f ? scale : 1.0f; }
const renderer::OverlayDrawData* game_hud_overlay(renderer::SceneRenderer& renderer) {
  if (g_game == nullptr) return nullptr;
  // The ground's surface time this frame draws, for the state file's clock (game_runner.h).
  g_game->note_surface_time(renderer.scene().ground_time_s());
  g_game->set_graphics_size(renderer.width(), renderer.height());
  g_game->set_graphics_display(gfx::display_encoding_name(renderer.display()),
                               renderer.display() != gfx::DisplayEncoding::Sdr);
  if (g_hud == nullptr || !g_hud->valid()) return nullptr;
  static bool said = false;
  std::string error;
  view::RendererTextures textures(renderer);
  if (!g_hud->build(g_game->hud(), game_result_panel(), renderer.width(), renderer.height(),
                    g_hud_display_scale, textures, g_hud_data, error)) {
    if (!said) {
      said = true;
      std::fprintf(stderr, "engine-view: game: the HUD cannot be drawn: %s\n", error.c_str());
    }
    return nullptr;
  }
  return g_hud_data.commands.empty() ? nullptr : &g_hud_data;
}
// The HUD's elements as the runner holds them and the overlay last drew them (game_hud.h).
JsonValue game_hud_elements() {
  if (g_game == nullptr) return JsonValue::array();
  return view::hud_elements_json(g_game->hud(),
                                 g_hud != nullptr && g_hud->valid() ? g_hud : nullptr);
}
// **ABI 7: the module's loading screen and its hand-over** (apps.md, "The loading presentation").
bool game_draws_loading() { return g_game != nullptr && g_game->has_loading(); }
// The milestone the module wants before its first tick: `player_controllable` without a module.
u32 game_ready_milestone() {
  return g_game != nullptr ? g_game->ready_milestone()
                           : static_cast<u32>(hotload::GameMilestone::PlayerControllable);
}
// The module's `game_loading` with the progress as it stands (`ready`: the last call, at the
// hand-over). It says its HUD from inside, which the frame then draws like any other.
void game_loading_call(bool ready) {
  if (!game_draws_loading()) return;
  profiling::LoadProgress p;
  profiling::progress_read(p);
  hotload::GameLoadProgress abi;
  abi.stages_done = p.stages_done;
  abi.stages_expected = p.stages_expected;
  abi.milestones = p.milestones;
  abi.fraction = p.fraction;
  abi.ready = ready ? 1u : 0u;
  abi.bytes_read = p.bytes_read;
  abi.items = p.items;
  abi.elapsed_ns = p.elapsed_ns > 0 ? static_cast<u64>(p.elapsed_ns) : 0u;
  abi.stage = p.stage;
  abi.detail = p.detail;
  g_game->loading(abi);
}
// One loading frame of the module's before the renderer: `game_loading`, then its HUD laid out into
// the presenter's own `hud` over the presenter's `textures`.
const renderer::OverlayDrawData* game_loading_overlay(view::GameHudOverlay& hud, u32 width,
                                                      u32 height, view::OverlayTextures& textures,
                                                      renderer::OverlayDrawData& out) {
  if (!game_draws_loading()) return nullptr;
  game_loading_call(false);
  if (!hud.valid()) return nullptr;
  std::string error;
  if (!hud.build(g_game->hud(), nullptr, width, height, g_hud_display_scale, textures, out,
                 error)) {
    return nullptr;
  }
  return out.commands.empty() ? nullptr : &out;
}
// Holds the module's first tick until its milestone; a replay's header says the tick instead.
void game_hold(u64 until_tick) {
  if (g_game != nullptr) g_game->hold(until_tick);
}
void game_release() {
  if (g_game != nullptr) g_game->release();
}
bool game_held() { return g_game != nullptr && g_game->held(); }
u64 game_first_tick() { return g_game != nullptr ? g_game->first_tick() : 0; }
i64 game_tick_ns() { return g_game != nullptr ? g_game->tick_ns() : 0; }  // FrameWorld::game_ms
i64 game_sound_ns() {  // FrameWorld::sound_ms: the runner's, or a module-less host's own
  return g_game != nullptr ? g_game->sound_ns() : view::solo_sound_ns();
}
#else
f32 g_hud_display_scale = 1.0f;  // the loading overlay's, set by the windowed loop
void append_player(renderer::SceneDesc&) {}
void chain_player(view::FlySession&) {}
renderer::Camera player_camera(const view::FlySession&, const view::FlyState&,
                               const renderer::Camera& walker_camera, bool, u64 = ~u64{0}) {
  return walker_camera;
}
bool game_draws_loading() { return false; }
u32 game_ready_milestone() { return 5; }  // player_controllable
void game_hold(u64) {}
void game_release() {}
bool game_held() { return false; }
u64 game_first_tick() { return 0; }
i64 game_tick_ns() { return 0; }
i64 game_sound_ns() { return 0; }
void game_loading_call(bool) {}
void note_game_graphics(const gfx::Device&, const renderer::ResolvedSettings&, u32, u32) {}
void poll_game() {}
bool game_over() { return false; }
bool game_failed() { return false; }
bool game_clock(view::SunDay&, view::WorldDay&) { return false; }
void game_new_run() {}
void set_hud_display_scale(f32 scale) { g_hud_display_scale = scale > 0.0f ? scale : 1.0f; }
void finish_game() {}
const renderer::OverlayDrawData* game_hud_overlay(renderer::SceneRenderer&) { return nullptr; }
bool attach_game_scene(renderer::SceneData&, std::string&) { return true; }
void keep_game_actors(renderer::SceneDesc&) {}
template <class World>
bool hand_over_game_props(World*, renderer::SceneRenderer& renderer, std::string* error) {
  return flush_walker_leaves(renderer, error);
}
#endif

#if ENGINE_VIEW_WORLD
// A streamed world answers the game's `nearest_placement` (world_view.h): without one, the game
// hears `NotFound` and the fixture drinks at its spring.
void attach_world_to_game([[maybe_unused]] view::ViewWorld& world) {
#if ENGINE_VIEW_GAME
  if (g_game == nullptr) {
    view::attach_solo_tiles(&world.placements());  // no module: the world's sound hears them
    return;
  }
  struct Query {
    static bool nearest(void* user, std::string_view kind, const WorldPos& from, f64 radius,
                        WorldPos& out, f64& distance) {
      return static_cast<view::ViewWorld*>(user)->nearest_placement(kind, from, radius, out,
                                                                    distance);
    }
    static void stats(void* user, u64& generated, f64& generate_ms) {
      static_cast<const view::ViewWorld*>(user)->query_stats(generated, generate_ms);
    }
  };
  g_game->set_placements(&Query::nearest, &world, &Query::stats);
  g_game->attach_sound_tiles(&world.placements());  // the drawn tiles' crowns, heard (S112)
  // The game's props ride the world's hand-over as a block after the tiles' (game_props.h).
  world.set_extra_block(&g_game->props().tail(), view::k_game_block_key);
#endif
}
#endif

// The walk's half, at the end of a session that had a walker.
void report_walk(const view::FlySession& session) {
  const view::Walker* walker = session.walker();
  if (walker == nullptr || !walker->available()) return;
  const view::WalkStats& s = walker->stats();
  const u32 hz = session.header().params.tick_hz > 0 ? session.header().params.tick_hz : 1u;
  g_report.have_walk = s.ticks > 0;
  g_report.walk_distance_m = s.distance_m;
  g_report.walk_seconds = static_cast<f64>(s.ticks) / static_cast<f64>(hz);
  g_report.walk_drops = s.drops;
}

// ---- the interactive camera: what main prepares, and what both frame loops share ------------
//
// `--interactive` flies `view::FlySession` from the window's input in the windowed loop in
// `main`; `--replay-input` flies the same session from a log, in that loop at the recording's
// pace or in `run_offscreen` at a fixed four ticks a frame. Everything about a session that does
// not need a device — the map, the log, its header, the refusals — is settled here first, so a
// log that cannot be replayed is refused before a window or a device is asked for.
struct Interactive {
  bool on = false;
  bool replay = false;
  input::ActionMap map;
  input::InputLog log;         // --replay-input: the recording
  view::SessionHeader header;  // a replay's, from its log; a live session's is built at start
  u64 log_hash = 0;            // the recording file's bytes, which name what a replay measured
  input::InputLog injected;    // --inject-input
  u64 inject_end = 0;          // the tick the injected session ended at
};

// The pending frames and the frame's start both loops share (frame_records.h, T212).
using view::frame_started;
using view::k_pending_frames;
using view::PendingFrame;

// Moves a folded frame's numbers into a record, if the fold is of a frame this loop submitted.
// `present_ids`, when given, gets the frame's present id beside its record, for the display times
// that come back after it (`fill_display_times`).
void take_folded(const renderer::SceneRenderer& renderer, u64& folded,
                 const PendingFrame (&pending)[k_pending_frames],
                 Vector<scene::FrameRecord>& records, Vector<u64>* present_ids = nullptr,
                 view::LongFrames* classify = nullptr, bool keep = true) {
  const renderer::Stats& stats = renderer.stats();
  if (stats.folded == folded) return;
  folded = stats.folded;
  const PendingFrame& p = pending[stats.last.submission % k_pending_frames];
  if (p.submission != stats.last.submission) return;
  // A window classifies each frame as it folds (`--report`'s long frames, T212) and keeps a record
  // only for `--benchmark`: an hour's session keeps ten frames and counts, never a list, and with
  // no record kept it builds none, since a record's strings and terrain levels allocate.
  if (!keep) {
    if (classify != nullptr) view::classify_folded(stats.last, p, *classify);
    return;
  }
  scene::FrameRecord record = renderer::frame_record(stats.last, 0, p.frame, p.time);
  view::fill_record(p, record);  // the loop's own numbers and its sections (frame_records.h)
  if (classify != nullptr) classify->add(record);
  records.push_back(std::move(record));
  if (present_ids != nullptr) present_ids->push_back(p.present_id);
}

// Each record's `shown_ms` and `latency_ms` (view::DisplayTimes), by the present id kept beside it.
void fill_display_times(const view::DisplayTimes& times, std::span<const u64> present_ids,
                        std::span<scene::FrameRecord> records) {
  for (u32 i = 0; i < records.size() && i < present_ids.size(); ++i) {
    records[i].shown_ms = times.shown_ms(present_ids[i]);
    records[i].latency_ms = times.latency_ms(present_ids[i]);
  }
}

int prepare_interactive(Options& options, Interactive& it) {
  it.on = true;
  it.replay = !options.replay_input.empty();
  std::string error;
  if (it.replay) {
    if (it.log.load(options.replay_input, &error) != io::Status::Ok) return fail("replay", error);
  }
  if (options.input_map.empty()) {
    // engine-view's own map; for a replay, the revision the log was recorded against, so a session
    // recorded before the time-lapse keys existed still replays (fly_camera.h, "The map's
    // revisions"). A log of another map is refused below with both hashes.
    it.map = view::default_fly_map();
    if (it.replay) (void)view::default_fly_map_for(it.log.map_hash(), it.map);
  } else {
    std::string text;
    JsonValue value;
    if (io::read_file(options.input_map, text) != io::Status::Ok) {
      return fail("input map", "cannot read " + options.input_map);
    }
    if (const JsonParseResult parsed = parse_json(text, value); !parsed.ok) {
      return fail("input map", options.input_map + ": " + parsed.message);
    }
    if (!it.map.from_json(value, &error)) return fail("input map", error);
  }
  view::FlyActions actions;
  if (!view::resolve_fly_actions(it.map, actions, &error)) return fail("input map", error);

  if (it.replay) {
    if (!view::session_from_json(it.log.session(), it.header, &error)) {
      return fail("replay", options.replay_input + ": " + error);
    }
    // A journal a session left when it died (T216) runs to the tick it last reached.
    if (it.log.has_through() && it.log.through().value > it.header.ticks)
      it.header.ticks = it.log.through().value;
    if (!view::trajectory_comparable(it.header)) {
      std::fprintf(stderr,
                   "engine-view: %s was recorded with fly camera integration version %u (float32 "
                   "positions); this build flies it as version %u (f64), so its trajectory hash "
                   "is not the recording's\n",
                   options.replay_input.c_str(), it.header.version, view::k_fly_version);
    }
    // The refusal the input module makes, made before anything is loaded: the same key would
    // mean another action, and the replay would diverge from its session without saying so.
    const input::InputState probe(it.map);
    if (!it.log.check_map(probe, &error)) return fail("replay", error);
    std::string bytes;
    if (io::read_file(options.replay_input, bytes) == io::Status::Ok) {
      it.log_hash = hash_bytes(bytes.data(), bytes.size());
    }
    // The scene the recording drew, unless the command line names another. The camera flies the
    // same path over either; the pictures are of whatever is loaded.
    const view::SessionHeader& h = it.header;
    if (options.scene.empty() && options.mesh.empty() && !options.procedural_given) {
      options.scene = h.scene;
      options.mesh = h.mesh;
      options.procedural = h.procedural;
      options.grid = h.grid;
      options.grid_instances = h.grid_instances;
    } else if (options.scene != h.scene || options.mesh != h.mesh) {
      std::fprintf(stderr,
                   "engine-view: replaying over a scene the recording did not draw (it drew "
                   "scene '%s' mesh '%s'); the camera flies the same path\n",
                   h.scene.c_str(), h.mesh.c_str());
    }
    // The rates the recording ran on (its `clock` block, R88), unless the command line names its
    // own: a replay starts the day, the world and the dunes where the live session did.
    if (h.has_clock) {
      if (!options.sun_rate.has_value()) options.sun_rate = h.sun_rate;
      if (!options.world_rate.has_value()) options.world_rate = h.world_rate;
      if (!options.time_rate_given) options.settings.time_rate = h.time_rate;
      if (!options.time_of_day.has_value() && h.time_of_day_h >= 0.0)
        options.time_of_day = h.time_of_day_h;
    }
  }
  if (!options.inject_input.empty()) {
    if (it.injected.load(options.inject_input, &error) != io::Status::Ok) {
      return fail("inject", error);
    }
    view::SessionHeader injected;
    it.inject_end = view::session_from_json(it.injected.session(), injected, nullptr)
                        ? injected.ticks
                        : it.injected.last_tick().value + 1;
  }
  return 0;
}

// A live session's header: this build, what the command line drew, and where the camera starts,
// with the tunables read once, here. The start is, in order: `--start` as given; the first frame
// of `path`, which is `--camera-path`'s or else the scene file's own (`Scene.camera_path`); or the
// orbit. The orbit frames the whole scene's bounds, which for the 5 km desert overlook put the
// first owner session 9 km out and a minute of flying from anything
// (docs/experiments/first-interactive-session-2026-09-24.md), so a scene with a path of its own
// starts where its path does.
view::SessionHeader live_header(const Options& options, const renderer::SceneData& scene_data,
                                const renderer::CameraPath* path) {
  view::SessionHeader h;
  h.engine_commit = build_stamp::commit();
  h.engine_dirty = build_stamp::dirty();
  h.scene = options.scene;
  h.mesh = options.mesh;
  h.procedural = options.procedural;
  h.grid = options.grid;
  h.grid_instances = options.grid_instances;
  renderer::Camera start;
  if (path != nullptr && !path->keys.empty() && !options.start_given) {
    start = renderer::camera_path_frame(*path, 0, path->frame_count());
  } else {
    start = renderer::orbit_camera(scene_data.center, scene_data.radius, options.orbit, 0);
    // The orbit's near plane is a hundredth of the scene's radius, which is right for a camera
    // that never comes closer than the scene's edge and 26 m for one flying low over the desert
    // overlook. Reversed-Z has depth to spare, so a camera that flies in gets a near one.
    if (start.znear > 0.05f) start.znear = 0.05f;
  }
  h.start = view::fly_state_from_camera(start);
  if (options.start_given) {
    // Given as numbers, so no C library turns a camera into them: the header carries exactly the
    // angles the command line said, in radians, the yaw brought into [-pi, pi].
    constexpr f64 k_to_radians = 3.14159265358979323846 / 180.0;
    f64 yaw_deg = static_cast<f64>(options.start_yaw_deg);
    while (yaw_deg > 180.0)
      yaw_deg -= 360.0;
    while (yaw_deg < -180.0)
      yaw_deg += 360.0;
    h.start.position = options.start_position;
    h.start.yaw = static_cast<f32>(yaw_deg * k_to_radians);
    h.start.pitch = static_cast<f32>(static_cast<f64>(options.start_pitch_deg) * k_to_radians);
  }
  h.fov_y = start.fov_y;
  h.znear = start.znear;
  h.params.tick_hz = static_cast<u32>(fly_tick_hz.get());
  const f64 speed = fly_speed.get();
  const f64 scene_speed = static_cast<f64>(scene_data.radius) * 0.1;
  h.params.speed =
      static_cast<f32>(speed > 0.0 ? speed : (scene_speed > 1.0e-3 ? scene_speed : 1.0e-3));
  h.params.fast = static_cast<f32>(fly_fast.get());
  h.params.slow = static_cast<f32>(fly_slow.get());
  h.params.look = static_cast<f32>(fly_look.get());
  h.params.turn_rate = static_cast<f32>(fly_turn_rate.get());
  h.params.pitch_limit = static_cast<f32>(fly_pitch_limit.get() * 3.14159265358979323846 / 180.0);
  // The walk mode's numbers, read once like the flight's, and whether it starts walking.
  h.has_walk = true;
  h.walking = options.walk;
  h.walk = view::walk_params_from_tunables();
  // The camera's mode (P14): `view.camera.mode`, read once and recorded, with the orbit's turn
  // rate.
  h.orbit = view::fly_orbit_from_tunables();
  h.turn_rate_deg_s = view::walk_turn_rate_from_tunables();
  // The clocks the session runs on (R88): a replay runs on them too.
  h.has_clock = true;
  h.sun_rate = options.sun_rate.value_or(renderer::sun_rate_tunable());
  if (!(h.sun_rate > 0.0)) h.sun_rate = 0.0;
  h.world_rate = options.world_rate.value_or(1.0);
  h.time_rate = options.time_rate_base;
  h.time_of_day_h = options.time_of_day.value_or(-1.0);
  // The live wind's start (W151): the base a first key steps from, read now and recorded, and the
  // scene's roughness its gusts are taken at.
  const view::WindStart wind = view::wind_start(scene_data.wind);
  h.has_wind = true;
  h.wind_mean_m_s = wind.mean_m_s;
  h.wind_to_deg = wind.to_deg;
  h.wind_roughness_m = wind.roughness_m;
#if ENGINE_VIEW_GAME
  // The game module whose calls this walk may depend on (fly_camera.h, the `game` block): a
  // replay of the recording needs the same module, and is refused without it.
  if (g_game != nullptr && g_game->started()) {
    h.has_game = true;
    h.game_module = g_game->module_name();
    h.game_build = g_game->build();
    // What the session restored (`--game-state`), carried in the recording so its replay restores
    // the same and not the file this session overwrites at its end; and the restored pose as the
    // session's start, unless `--start` says where (roadmap P47).
    if (g_game->restored_json().is_object()) h.game_restored = g_game->restored_json();
    if (const view::GameRunner::SavedSession* saved = g_game->restored_session();
        saved != nullptr && !options.start_given) {
      view::GameRunner::apply_pose(*saved, h);
    }
  }
#endif
  return h;
}

// The ground as the frames draw it, for the walker (walk.h): the scene's grid and, with a moving
// terrain, the finest level's pair of fields and blend — what is drawn round the walker. A terrain
// at its rest pose is still, whatever the motion's rate. Drawn from the world's tiles, the grid is
// not drawn: the finest tile level's lattice and the tiles' source instead.
view::DrawnGround drawn_ground(const renderer::TerrainMotion& lapse,
                               const renderer::SceneData& scene) {
  view::DrawnGround d;
  if (scene.terrain.enabled) d.lattice = renderer::terrain_scene_lattice(scene.terrain);
  if (!lapse.active() || lapse.level_count() == 0) return d;
  const renderer::TerrainLevelSet* set = lapse.level_set();
  const bool tiled =
      set != nullptr && !set->grid_drawn() && set->source() != nullptr && lapse.level_count() > 1;
  u32 finest = tiled ? 1u : 0u;  // an undrawn grid is not a candidate
  for (u32 k = finest + 1; k < lapse.level_count(); ++k) {
    if (lapse.level_stats(k).spacing_m < lapse.level_stats(finest).spacing_m) finest = k;
  }
  if (tiled) {
    d.tiles = set->source();
    d.lattice = set->lattice(finest);
  }
  const renderer::TerrainMotion::LevelStats s = lapse.level_stats(finest);
  d.time_a = s.time_a;
  d.time_b = s.time_b > s.time_a ? s.time_b : s.time_a;
  d.blend = d.time_b > d.time_a ? s.blend : 0.0;
  d.moving = d.time_b != d.time_a || d.time_a != scene.terrain.time_s;
  return d;
}

#if ENGINE_VIEW_WATER
// ---- wading (brief-water: roadmap S63; docs/subsystems/water.md, "Wading") --------------------
// The scene's water bodies, as the reader left them on their meshes' info, and the scene's ground
// at its own time: the walker asks the depth at its feet each tick (walk.h, "Wading"), and the
// water capability answers it (`water::depth_at`) — a function of the position and the scene, so a
// walk through water replays bit for bit. A scene with no water attaches nothing, and its walker is
// the one it always was. Declared before the walker, so it outlives it.
struct Wading {
  Vector<water::Body> bodies;
  std::unique_ptr<renderer::TerrainSampler> terrain;
  scene_gen::Ground ground;

  static f32 depth(const void* self, WorldPos at) noexcept {
    const Wading& w = *static_cast<const Wading*>(self);
    return water::depth_at(std::span<const water::Body>(w.bodies.data(), w.bodies.size()), w.ground,
                           at);
  }
  // **A game module's water at a point** (ABI 10, A43; water/query.h): the bodies with the depth
  // maps the reader cooked beside their meshes, and the channels' solved stations.
  water::WaterQuery query;
  static bool sample(const void* self, f64 x, f64 z, hotload::WaterSample& out) noexcept {
    water::WaterPoint p;
    static_cast<const Wading*>(self)->query.sample(WorldPos{x, 0.0, z}, p);
    out.wet = p.wet ? 1u : 0u;
    out.level = p.level;
    out.depth = p.depth;
    out.velocity[0] = p.velocity.x;
    out.velocity[1] = p.velocity.y;
    out.source = p.source;
    out.index = p.index;
    return true;
  }
  void attach(const renderer::SceneData& scene, view::Walker& walker) {
    bodies.clear();
#if ENGINE_VIEW_GAME
    // Dry is an answer: a scene with no water answers every point dry, in a build that has water.
    if (g_game != nullptr) g_game->set_water(&Wading::sample, this);
#endif
    Vector<const renderer::SceneWaterDepth*> maps;  // the bodies' cooked depth maps, in order
    for (const renderer::SceneMeshInfo& info : scene.mesh_info) {
      if (!info.water.has_value()) continue;
      water::Channel channel;
      if (info.water->channel &&
          water::read_channel(info.water->channel_source, channel, nullptr)) {
        query.add_channel(std::move(channel));
      }
      water::Body body;
      if (!water::read_body(info.water->body, body, nullptr)) continue;
      bodies.push_back(std::move(body));
      maps.push_back(&info.water->depth);
    }
    if (bodies.empty() && query.empty()) return;
    if (scene.terrain.enabled) {
      terrain = std::make_unique<renderer::TerrainSampler>(scene.terrain);
      if (terrain->ok()) ground = terrain->provider().view();
    }
    // A body that fills is flooded over the same ground the scene's reader flooded it over
    // (water.md, "A body that fills"), so the walker wades in its region and not in every hollow
    // below its level within its bound. The reader has already refused one that cannot fill; one
    // that fails here keeps the unflooded answer.
    for (water::Body& body : bodies)
      if (body.fill) (void)water::fill_body(body, ground, nullptr);
    query.prepare(&ground);  // and the channels' index, once
    for (u32 b = 0; b < bodies.size(); ++b) {
      const renderer::SceneWaterDepth& d = *maps[b];
      water::DepthMap map;
      map.size = d.size;
      map.origin = d.origin;
      map.texel_m = d.texel_m;
      map.depth_max = d.depth_max;
      map.bank_max = d.bank_max;
      map.texels = d.texels;
      query.add_body(bodies[b], std::move(map));
    }
    if (!bodies.empty()) walker.set_water(&Wading::depth, this);
  }
};
#endif

// The session's walk block, beside the walker's own (apps.md, "Walking"): how it started, where it
// is now, and how often F switched it.
JsonValue walk_summary(const view::FlySession& session, const view::Walker& walker) {
  JsonValue out = walker.summary_json();
  out.set("start", session.header().walking ? "walk" : "fly");
  out.set("mode", session.walking() ? "walk" : "fly");
  out.set("mode_changes", static_cast<u64>(session.mode_changes()));
  out.set("available", walker.available());
  return out;
}

// The summary's `interactive` block: how the session was driven, its header, and the trajectory
// it flew — the hash over every tick's camera, where it ended, and its markers.
JsonValue interactive_summary(const Interactive& it, const view::FlySession& session,
                              const Options& options) {
  JsonValue out = JsonValue::object();
  out.set("mode", it.replay ? "replay" : "live");
  out.set("map", it.map.hash());
  out.set("record_input", options.record_input);
  out.set("replay_input", options.replay_input);
  out.set("inject_input", options.inject_input);
  view::SessionHeader header = session.header();
  header.ticks = session.tick().value;
  out.set("session", view::session_to_json(header));
  JsonValue trajectory =
      view::trajectory_to_json(session.trajectory(), header.params.tick_hz, header.orbit);
  if (!view::trajectory_comparable(header)) {
    // A session recorded with float32 positions, flown in f64 (fly_camera.h, `k_fly_version`): the
    // same session, a different trajectory, so its hash says nothing about the recording's.
    trajectory.set("comparable", false);
    trajectory.set("recorded_version", static_cast<u64>(header.version));
    trajectory.set(
        "why", "the session was recorded with fly camera integration version " +
                   std::to_string(header.version) + " (float32 positions) and flown with version " +
                   std::to_string(view::k_fly_version) +
                   " (f64): its trajectory hash cannot be compared with the recording's");
  }
  out.set("trajectory", std::move(trajectory));
  if (session.walker() != nullptr) out.set("walk", walk_summary(session, *session.walker()));
  // The camera's mode (P14): `follow` or `orbit`, and an orbit's turn rate and the ticks the rate
  // held the body's turn short of the way the keys pointed.
  out.set("camera_mode", header.orbit ? "orbit" : "follow");
  if (header.orbit) {
    out.set("turn_rate_deg_s", static_cast<f64>(header.turn_rate_deg_s));
    out.set("turn_limited_ticks", session.turn_limited_ticks());
  }
#if ENGINE_VIEW_ANIMATION && ENGINE_VIEW_GAME
  // --player: the rig, the collapse and the body's actor block (player.h).
  if (g_player != nullptr) {
    JsonValue player = g_player->summary_json(g_actors);
    // The camera's mode at the end (P53): `first` or `third`, the presses of `camera` that
    // switched it, the ticks walked in third person, and the boom the third-person camera stands
    // on.
    player.set("camera", session.third_person() ? "third" : "first");
    player.set("camera_toggles", static_cast<u64>(session.camera_toggles()));
    player.set("third_person_ticks", session.third_person_ticks());
    const view::FlyBoom boom = third_person_boom();
    player.set("boom_m", static_cast<f64>(boom.back_m));
    player.set("boom_height_m", static_cast<f64>(boom.up_m));
    player.set("boom", boom_json(session));  // the cast (P14)
    out.set("player", std::move(player));
  }
#endif
#if ENGINE_VIEW_GAME
  if (g_game != nullptr && g_game->started()) {
    JsonValue game = g_game->summary_json();
    // The HUD's overlay as drawn (game_hud.h): the font it was sized to, the panel, the atlas's
    // uploads and their cost.
    if (g_hud != nullptr && g_hud->valid()) game.set("overlay", g_hud->summary_json());
    game.set("hud_elements", game_hud_elements());
    out.set("game", std::move(game));
  }
#endif
  return out;
}

// The most distinct codes of one colour channel down any one column of a captured image, at the
// image's own depth (`FlythroughOutput::capture_levels`): what says a 10-bit window holds more than
// 8 bits, read back before the PNG's reduction. 0 for a format it does not read.
u32 capture_levels(const gfx::Capture& shot) {
  const u32 steps = gfx::display_steps(shot.format);
  if (steps == 0 || shot.bytes_per_pixel != 4) return 0;
  const bool ten = steps == 1023;
  Vector<u8> seen(steps + 1);
  u32 best = 0;
  for (u32 c = 0; c < 3; ++c) {
    for (u32 x = 0; x < shot.width; ++x) {
      for (u8& s : seen)
        s = 0;
      u32 n = 0;
      for (u32 y = 0; y < shot.height; ++y) {
        u32 word = 0;
        std::memcpy(&word, shot.bytes.data() + 4 * (u64{y} * shot.width + x), sizeof(word));
        const u32 code = ten ? (word >> (10 * c)) & 1023u : (word >> (8 * c)) & 255u;
        if (seen[code] == 0) {
          seen[code] = 1;
          ++n;
        }
      }
      if (n > best) best = n;
    }
  }
  return best;
}

// The summary's `output` block (scene::FlythroughOutput, renderer.md "The output encode"): the
// target the picture was quantized into — the swapchain's image in a window, the renderer's own
// 8-bit target offscreen — its bits a channel and the dither; a window adds the swapchain's colour
// space, what `--present-bits` asked for and whether the surface offers 10 bits at all.
scene::FlythroughOutput output_summary(const renderer::SceneRenderer& view,
                                       const renderer::ResolvedSettings& resolved,
                                       const Options& options, const gfx::Swapchain* swapchain,
                                       u32 levels = 0, bool hdr_metadata = false) {
  scene::FlythroughOutput out;
  out.capture_levels = levels;
  out.format = gfx::format_name(view.color_format());
  out.bits = gfx::display_bits(view.color_format());
  out.dither = resolved.settings.dither;
  // E39: the encode, what was asked for, and an HDR encoding's display and where it came from.
  out.encoding = gfx::display_encoding_name(view.display());
  out.present_format = gfx::present_format_name(options.present_format);
  if (view.display() != gfx::DisplayEncoding::Sdr) {
    const renderer::DisplayLevels display = renderer::display_levels(resolved.settings);
    out.peak_nits = display.peak_nits;
    out.paper_white_nits = display.paper_white_nits;
    out.peak_source = display.peak_source;
    out.paper_white_source = display.paper_white_source;
  }
  out.hdr_metadata = hdr_metadata;
  if (swapchain != nullptr) {
    out.color_space = gfx::color_space_name(swapchain->surface_color_space());
    out.requested_bits = options.present_bits == 0   ? "auto"
                         : options.present_bits == 8 ? "8"
                                                     : "10";
    out.ten_bit_offered = swapchain->offers_ten_bit();
    for (const gfx::SurfaceFormat& f : swapchain->offered())
      out.offers.push_back(
          gfx::describe_surface_formats(std::span<const gfx::SurfaceFormat>(&f, 1)));
  }
  return out;
}

// **Where the rays end and the maps begin** (renderer.md, "Rays near, maps far"): the hybrid's
// distances, the casters' horizon, and the last frame's cascades — each one's camera depths and the
// world a texel spans — which is what the ray distance is chosen against. One JSON object, the
// summary line's `shadow_fit`; a run along a path prints it on stderr instead (`describe_run`).
std::string shadow_fit_json(const renderer::ResolvedSettings& resolved,
                            const renderer::SceneRenderer& view) {
  char line[256];
  std::snprintf(line, sizeof(line),
                "{\"ray_distance_m\":%.2f,\"ray_band_m\":%.2f,\"caster_horizon_m\":%.2f,"
                "\"cascades\":[",
                resolved.hybrid ? static_cast<f64>(resolved.settings.shadow_ray_distance_m) : 0.0,
                resolved.hybrid ? static_cast<f64>(resolved.settings.shadow_ray_band_m) : 0.0,
                static_cast<f64>(resolved.caster_horizon_m));
  std::string text = line;
  const renderer::ShadowCascades& fit = view.shadow_cascades();
  for (u32 c = 0; resolved.csm && c < fit.count; ++c) {
    std::snprintf(line, sizeof(line), "%s{\"near_m\":%.3f,\"far_m\":%.3f,\"texel_m\":%.5f}",
                  c > 0 ? "," : "", static_cast<f64>(fit.splits[c]),
                  static_cast<f64>(fit.splits[c + 1]),
                  static_cast<f64>(fit.cascades[c].texel_world));
    text += line;
  }
  text += "]}";
  return text;
}

// What a run drew and on what, into a flythrough summary: the scene, the path (a camera path, or
// a replayed session's log), every mesh's identity and one hash over all of them, and the
// renderer's settings. Shared by the flythrough, the offscreen replay and a live session's
// `--benchmark`, so the three summaries name what they measured the same way.
void describe_run(const renderer::SceneData& scene_data, const Options& options,
                  const std::string& path_name, u64 path_hash,
                  const renderer::ResolvedSettings& resolved, const renderer::SceneRenderer& view,
                  const renderer::GpuScene& gpu_scene, scene::FlythroughSummary& summary) {
  // The summary has no field for the cascades' fit; a run with maps says it beside it.
  if (resolved.csm) {
    std::fprintf(stderr, "engine-view: shadow fit %s\n", shadow_fit_json(resolved, view).c_str());
  }
  summary.scene = !scene_data.name.empty() ? scene_data.name : options.scene;
  summary.scene_hash = renderer::hash_hex(scene_data.file_hash);
  summary.path = path_name;
  summary.path_hash = renderer::hash_hex(path_hash);
  summary.reconstruction = renderer::reconstruction_block(view.reconstruction());  // ADR-0064
  summary.resolve_diagnose = view.resolve_diagnose();  // R283: not 0, a diagnostic's numbers
  u64 identity = hash_combine(scene_data.file_hash, path_hash);
  for (u32 m = 0; m < scene_data.parts.size(); ++m) {
    const renderer::SourceMesh& source = scene_data.sources[m];
    identity = hash_combine(identity, source.source_hash);
    scene::MeshIdentity mesh;
    const bool described = m < scene_data.mesh_info.size();
    mesh.name = described ? scene_data.mesh_info[m].name : std::string();
    mesh.source = described ? scene_data.mesh_info[m].origin : "scene";
    mesh.path = source.container.empty() ? mesh.source : source.container;
    mesh.hash = renderer::hash_hex(source.source_hash);
    mesh.clusters = scene_data.parts[m].cluster_count;
    const geometry::ClusterMeshPart& part = scene_data.parts[m];
    for (u32 c = 0; c < part.leaf_cluster_count; ++c)
      mesh.triangles +=
          scene_data.lod.mesh.clusters[part.first_cluster + part.first_leaf_cluster + c]
              .triangle_count;
    summary.meshes.push_back(std::move(mesh));
  }
  summary.identity = renderer::hash_hex(identity);
  summary.width = view.width();
  summary.height = view.height();
  summary.views = renderer::view_layout_name(resolved.settings.views);
  summary.raster = renderer::raster_name(resolved.settings.raster);
  summary.shadows = renderer::resolved_shadow_name(resolved);
  summary.occlusion = resolved.occlusion;
  summary.lod_px = resolved.settings.lod_px;
  summary.stream = resolved.stream;
  summary.page_budget_bytes = resolved.settings.page_budget_bytes;
  summary.instances = scene_data.instances.size();
  summary.pairs = scene_data.pair_count;
  summary.pair_breakdown = gpu_scene.pair_summary();
  summary.clusters = scene_data.cluster_count();
  if (view.valid()) renderer::summarize_rt(view.stats().rt, summary.rt);
  renderer::summarize_textures(gpu_scene, summary.textures);
  // Offscreen's target; a window's run puts its swapchain's in after this.
  summary.output = output_summary(view, resolved, options, nullptr);
}

// `--present`'s names onto Vulkan's; "" (none asked for) is MAX_ENUM, which leaves the choice to
// `SwapchainDesc::vsync`.
VkPresentModeKHR vk_present_mode(const std::string& name) {
  view::PresentMode mode = view::PresentMode::Fifo;
  if (name.empty() || !view::parse_present_mode(name, &mode)) return VK_PRESENT_MODE_MAX_ENUM_KHR;
  switch (mode) {
    case view::PresentMode::Fifo: return VK_PRESENT_MODE_FIFO_KHR;
    case view::PresentMode::FifoRelaxed: return VK_PRESENT_MODE_FIFO_RELAXED_KHR;
    case view::PresentMode::Mailbox: return VK_PRESENT_MODE_MAILBOX_KHR;
    case view::PresentMode::Immediate: return VK_PRESENT_MODE_IMMEDIATE_KHR;
    case view::PresentMode::FifoLatestReady: return VK_PRESENT_MODE_FIFO_LATEST_READY_KHR;
  }
  return VK_PRESENT_MODE_MAX_ENUM_KHR;
}

// The summary's name for the mode a swapchain got.
const char* present_mode_name(VkPresentModeKHR mode) {
  switch (mode) {
    case VK_PRESENT_MODE_FIFO_KHR: return "fifo";
    case VK_PRESENT_MODE_FIFO_RELAXED_KHR: return "fifo_relaxed";
    case VK_PRESENT_MODE_MAILBOX_KHR: return "mailbox";
    case VK_PRESENT_MODE_IMMEDIATE_KHR: return "immediate";
    case VK_PRESENT_MODE_FIFO_LATEST_READY_KHR: return "fifo_latest_ready";
    default: return "other";
  }
}

// The summary's `presentation` block for a windowed run (scene::FlythroughPresentation): the
// swapchain, the loop's depth and pacer, and the distributions of the waits and display times the
// records carry.
scene::FlythroughPresentation presentation_summary(const Options& options,
                                                   const gfx::Swapchain& swapchain,
                                                   std::span<const scene::FrameRecord> records,
                                                   u32 recreated, const view::DisplayPacer* pacer,
                                                   u32 max_hz, u64 ceiling_waits,
                                                   u32 fullscreen_toggles) {
  scene::FlythroughPresentation out;
  out.present_mode = present_mode_name(swapchain.present_mode());
  out.requested_mode =
      options.present.empty() ? (options.vsync ? "auto" : "no-vsync") : options.present;
  out.image_count = swapchain.image_count();
  out.requested_images = options.swapchain_images;
  out.frames_in_flight = options.frames_in_flight;
  out.pacing = pacer != nullptr ? "display" : "off";
  out.max_hz = pacer != nullptr ? 0 : max_hz;
  out.ceiling_waits = ceiling_waits;
  if (pacer != nullptr) {
    out.pace_misses = pacer->misses();
    out.pace_switches = pacer->switches();
  }
  out.borderless = options.borderless;
  out.fullscreen = options.fullscreen;
  out.fullscreen_toggles = fullscreen_toggles;
  out.refresh_ms = static_cast<f64>(swapchain.refresh_ns()) / 1.0e6;
  out.present_timing = swapchain.present_timing();
  out.recreated = recreated;
  out.suboptimal = swapchain.suboptimal_presents();
  Vector<f64> wait;
  Vector<f64> acquire;
  Vector<f64> present;
  Vector<f64> pace;
  Vector<f64> submit;
  Vector<f64> shown;
  Vector<f64> latency;
  for (const scene::FrameRecord& r : records) {
    wait.push_back(r.wait_ms);
    acquire.push_back(r.acquire_ms);
    present.push_back(r.present_ms);
    pace.push_back(r.pace_ms);
    submit.push_back(r.submit_ms);
    if (r.shown_ms > 0.0) shown.push_back(r.shown_ms);
    if (r.latency_ms > 0.0) latency.push_back(r.latency_ms);
  }
  auto of = [](const Vector<f64>& v) {
    return renderer::percentiles(std::span<const f64>(v.data(), v.size()));
  };
  out.wait_ms = of(wait);
  out.acquire_ms = of(acquire);
  out.present_ms = of(present);
  out.pace_ms = of(pace);
  out.submit_ms = of(submit);
  out.shown_ms = of(shown);
  out.latency_ms = of(latency);
  out.timed_frames = latency.size();
  return out;
}

// What a live session's recording is stamped with before it is saved, at its normal end and on
// a lost device's turn alike (view::LostRecords::finish_recording, T212): the map's hash and the
// session header with the number of ticks it ran, so a replay runs exactly those.
struct RecordingStamp {
  const Interactive* it = nullptr;
  const view::FlySession* session = nullptr;
};
void stamp_recording(void* context, input::InputLog& recording) {
  const RecordingStamp& s = *static_cast<const RecordingStamp*>(context);
  view::SessionHeader header = s.session->header();
  header.ticks = s.session->tick().value;
  // A module held past the walker's first tick (ABI 7, `game_ready_milestone`): the tick it was
  // released at, which a replay holds it to instead of its own milestones (fly_camera.h).
  if (game_ready_milestone() > 5 && !game_held()) header.game_release_tick = game_first_tick();
  recording.set_map(s.it->map);
  recording.set_session(view::session_to_json(header));
}

// Saves a live session's recording: its events, stamped (`stamp_recording`).
bool save_recording(const Options& options, const Interactive& it, const view::FlySession& session,
                    input::InputLog& recording, std::string& error) {
  RecordingStamp stamp{&it, &session};
  stamp_recording(&stamp, recording);
  const io::Status status = recording.save(options.record_input);
  if (status != io::Status::Ok) {
    error = "cannot write " + options.record_input + ": " + io::status_name(status);
    return false;
  }
  return true;
}

// The summary's `load` block (FlythroughSummary version 17; apps.md, "The summary's load block"):
// what the load read for its meshes and textures (`renderer::SceneLoadReport`), what the device's
// pipeline cache did (`gfx::PipelineCacheReport`), every pipeline it made (pipeline_batch.h) and
// the resolve compiled from the scene file (`early`, renderer/early_pipelines.h; R205).
JsonValue load_summary(const renderer::SceneLoadReport& load, const gfx::Device& device,
                       const renderer::EarlyPipelines& early) {
  const gfx::PipelineCacheReport& cache = device.pipeline_cache();
  JsonValue out = JsonValue::object();
  out.set("meshes", JsonValue(load.meshes));
  out.set("threads", JsonValue(load.threads));
  out.set("materials", JsonValue(load.materials));  // the pack it drew with; "" none (T103)
  out.set("meshes_ms", JsonValue(load.meshes_ms));
  out.set("instances_floating", JsonValue(load.instances_floating));
  out.set("instances_in_structures", JsonValue(load.instances_in_structures));  // need 153 (f)
  out.set("instances_buried", JsonValue(load.instances_buried));
  JsonValue textures = JsonValue::object();
  textures.set("references", JsonValue(load.references));
  textures.set("distinct", JsonValue(load.textures));
  textures.set("trusted", JsonValue(load.trusted));
  textures.set("built", JsonValue(load.built));
  textures.set("unbuilt", JsonValue(load.unbuilt));
  textures.set("ms", JsonValue(load.textures_ms));
  out.set("textures", std::move(textures));
  JsonValue images = JsonValue::object();
  images.set("from_index", JsonValue(load.images_from_index));
  images.set("hashed", JsonValue(load.images_hashed));
  images.set("reads", JsonValue(load.source_image_reads));
  images.set("bytes", JsonValue(load.source_image_bytes));
  out.set("source_images", std::move(images));
  JsonValue pipelines = JsonValue::object();
  pipelines.set("enabled", JsonValue(cache.enabled));
  pipelines.set("path", JsonValue(cache.path));
  pipelines.set("loaded", JsonValue(cache.loaded));
  pipelines.set("loaded_bytes", JsonValue(cache.loaded_bytes));
  pipelines.set("ignored", JsonValue(cache.ignored));
  out.set("pipeline_cache", std::move(pipelines));
  out.set("pipelines", gfx::pipeline_creations_json(device));  // R149
  out.set("early", renderer::early_summary(&early));
  return out;
}

// The pipeline cache's directory (gfx.md, "The pipeline cache"): `<ddc>/pipeline-cache` beside the
// derived data the load reads — the root `--ddc` names, or the one found above the executable —
// and none with `--no-cache`, which reads and writes no derived data at all.
std::string pipeline_cache_dir(const Options& options) {
  if (!options.cache) return {};
  return gfx::pipeline_cache_dir(options.ddc.empty()
                                     ? geometry::find_ddc_root(platform::executable_directory())
                                     : options.ddc);
}

// The offscreen target's colour format, an HDR `--present-format`'s or the renderer's default: the
// early resolve compile's key has it as the renderer's does (renderer/early_pipelines.h, R205).
gfx::Format offscreen_format(const Options& options) {
  const gfx::DisplayEncoding display = gfx::present_format_encoding(options.present_format);
  return display != gfx::DisplayEncoding::Sdr ? gfx::display_encoding_format(display)
                                              : renderer::SceneRenderer::Desc{}.color_format;
}

// Every path's device: the adapter, validation, the pipeline cache, and a test's device profile,
// which only a test's main can give (gfx/test_profile.h; apps.md, "Running as a weaker card").
gfx::DeviceOptions device_options_of(const Options& options) {
  gfx::DeviceOptions device_options;
  device_options.adapter_index = options.adapter;
  device_options.validation = options.validation;
  device_options.pipeline_cache_dir = pipeline_cache_dir(options);
  device_options.overrides = gfx::test_device_overrides();
  return device_options;
}

// `--reference <spp>`: the whole run offscreen, with no window, no surface and no swapchain
// (docs/plan/04-renderer.md §4.8, docs/subsystems/renderer.md "Reference renderer"). A converged
// picture is minutes of compute showing nothing until it is done, the machines that run the
// nightly comparison have no display, and the renderer has never needed a window — so this path
// creates the device without the presentation extensions and goes straight to the offscreen
// contract. It shares the flags and the exit codes with the windowed path; what it does not
// share is the frame loop, because there is one frame.
int run_reference(Options& options) {
  std::string error;
  const gfx::DeviceOptions device_options = device_options_of(options);
  gfx::Device device;
  if (!device.create(device_options, &error)) return unavailable("no Vulkan device", error);
  // T212: a loss here writes the report (and the trace); `--reference` keeps no records.
  device.set_lost_handler(view::on_device_lost, &g_report);

  int exit_code = 0;
  renderer::SceneData scene_data;
  renderer::ResolvedSettings resolved;
  renderer::ResolvedSettings scene_requested;
  renderer::GpuScene scene;
  renderer::SceneRenderer view_renderer;
  renderer::ReferenceRenderer reference;
  renderer::ReferenceFrame frame;
  bench::MachineState machine_start;
  bench::MachineState machine_end;
  bool captured = false;
#if ENGINE_VIEW_ANIMATION
  std::unique_ptr<AnimatedScene> animated;
#endif
  u32 skinned_instances = 0;
  do {
    renderer::SceneDesc desc;
    desc.procedural = options.procedural == "shredded-atlas" ? renderer::Procedural::shredded_atlas
                                                             : renderer::Procedural::heightfield;
    desc.lod = options.lod;
    desc.heightfield_grid = options.grid;
    desc.grid_instances = options.grid_instances;
    desc.ddc = options.ddc;
    desc.materials = options.materials;
    desc.cache = options.cache;
    // Loading keeps the page table only when someone is going to stream from it: the layout itself
    // is what the derived-data cache key promises and runs either way.
    desc.stream = options.settings.stream;
    if (!options.scene.empty()) {
      renderer::SceneFileOptions file_options;
      file_options.overlay = options.overlay;
      renderer::scene_file_options(request_of(options), file_options);  // `--ground-time`
      if (!renderer::read_scene_file(options.scene, file_options, desc, error)) {
        exit_code = fail("scene", error);
        break;
      }
      // A streamed world's own instances get forms cut for this session's projection and LOD.
      renderer::authored_rules(options.settings, options.height, renderer::Camera{}.fov_y,
                               desc.authored);
    } else {
      desc.meshes.push_back(options.mesh);
    }
#if ENGINE_VIEW_ANIMATION
    // The same three steps the windowed path takes, in the same order and through the same
    // functions: which instances are skinned (before the load, because the deform table is laid
    // out from it), the entities and their clips (after it), and **one** tick. One, because a
    // reference render is one frame — so what it draws is the pose the windowed path's first
    // frame would draw, and `--frames` means nothing here.
    if (!view::prepare_animation(animated, desc, animation_options(options), error)) {
      exit_code = fail("clips", error);
      break;
    }
#endif
    if (!renderer::load_scene(desc, scene_data, error)) {
      exit_code = fail("mesh", error);
      break;
    }
    look_overrides(options, scene_data);  // `--sky-disc-scale`
#if ENGINE_VIEW_ANIMATION
    if (animated) {
      if (!view::attach_instances(*animated, desc, scene_data, animation_options(options), error)) {
        exit_code = fail("animate", error);
        break;
      }
      skinned_instances = animated->instances;
      view::step_animation(*animated);  // one step, on the frame clock
      animated->clock = "frames";
      animated->clock_hz = view::k_animation_hz;
      animated->clock_ticks = 1;
    }
#endif
    // The settings against the loaded scene — the page budget's percentage and the morph weights
    // — through the renderer's function, which `render.*` calls too.
    if (!renderer::settings_for(request_of(options), scene_data, options.settings, &error)) {
      exit_code = fail("settings", error);
      break;
    }
    renderer::resolve_settings(options.settings, device.features(), &scene_data, resolved);
    const renderer::RenderAvailability availability =
        renderer::check_availability(resolved, device.features());
    if (availability != renderer::RenderAvailability::Ok) {
      exit_code = unavailable(renderer::unavailable_reason(availability, device).c_str(), "");
      break;
    }
    std::string why;
    if (!renderer::reference_available(resolved, device, &why)) {
      exit_code = unavailable((std::string(device.adapter().name) + " " + why).c_str(), "");
      break;
    }
    scene_requested = resolved;
    if (!scene.create(device, scene_data, resolved, &error)) {
      exit_code = fail("scene", error);
      break;
    }
    resolved = scene.resolved();
    renderer::SceneRenderer::Desc renderer_desc;
    renderer_desc.width = options.width;
    renderer_desc.height = options.height;
    renderer_desc.offscreen = true;
    renderer_desc.shader_manifest = options.shaders;
    if (!view_renderer.create(device, scene, scene_requested, renderer_desc, &error)) {
      exit_code = fail("renderer", error);
      break;
    }
    renderer::ReferenceRenderer::Desc reference_desc;
    reference_desc.shader_manifest = options.shaders;
    if (!reference.create(device, scene, view_renderer, reference_desc, &error)) {
      exit_code = fail("reference", error);
      break;
    }
    renderer::ReferenceSettings reference_settings;
    reference_settings.sky_time_s = sky_offset_s(options, scene_data);
    reference_settings.spp = options.reference;
    reference_settings.max_bounces = options.bounces;
    reference_settings.batch = options.spp_batch;
    reference_settings.finest = options.finest;
#if ENGINE_VIEW_ANIMATION
    if (animated) {
      reference_settings.joints = animated->system.joint_matrices();
      reference_settings.instance_joints = {animated->runs.data(), animated->runs.size()};
    }
#endif
    machine_start = bench::sample_machine_state(bench::k_sample_window_ms);
    const renderer::Camera camera =
        renderer::orbit_camera(scene_data.center, scene_data.radius, options.orbit, 0);
    if (!reference.render(camera, reference_settings, frame, &error, reference_progress, nullptr)) {
      exit_code = fail("reference", error);
      break;
    }
    machine_end = bench::sample_machine_state_after_own_gpu_work(bench::k_sample_window_ms);
    if (!options.capture.empty()) {
      const io::Status status =
          image::write_png(options.capture, frame.width, frame.height, 4,
                           std::span<const u8>(frame.color.data(), frame.color.size()));
      if (status != io::Status::Ok) {
        exit_code = fail("capture", std::string("cannot write ") + options.capture + ": " +
                                        io::status_name(status));
        break;
      }
      captured = true;
    }
  } while (false);

  view_renderer.sample_gpu_memory();
  const renderer::Stats stats = view_renderer.stats();
  reference.destroy();
  view_renderer.destroy();
  scene.destroy();
  device.destroy();

  if (exit_code == 0) {
    JsonValue machine = JsonValue::object();
    machine.set("start", bench::machine_state_json(machine_start));
    machine.set("end", bench::machine_state_json(machine_end));
    const std::string machine_text = write_json(machine, JsonWriteOptions{.pretty = false});
    // The caveat first and the summary last (see the windowed summary for why the order matters).
    (void)bench::warn_if_busy(bench::worst_of(machine_start, machine_end), bench::QuietThresholds{},
                              stderr);
    std::printf(
        "{\"reference\":true,\"spp\":%u,\"bounces\":%u,\"finest\":%s,\"width\":%u,\"height\":%u,"
        "\"seconds\":%.3f,\"trace_ms\":%.3f,\"samples\":%u,\"visible_pairs\":%u,"
        "\"clusters\":%u,\"leaf_clusters\":%u,\"triangles\":%u,\"instances\":%u,"
        "\"skinned_instances\":%u,"
        "\"gpu_memory\":{\"budget_mib\":%llu,\"used_mib\":%llu,"
        "\"device_local_total_mib\":%llu},\"machine_state\":%s,\"captured\":%s}\n",
        frame.samples, options.bounces, options.finest ? "true" : "false", frame.width,
        frame.height, frame.seconds, frame.trace_ms, frame.samples, frame.visible_pairs,
        scene_data.cluster_count(), scene_data.leaf_count(), scene_data.lod.leaf_triangle_count,
        scene_data.instances.size(), skinned_instances,
        static_cast<unsigned long long>(stats.gpu_memory.budget_mib),
        static_cast<unsigned long long>(stats.gpu_memory.used_mib),
        static_cast<unsigned long long>(stats.gpu_memory.device_local_total_mib),
        machine_text.c_str(), captured ? "true" : "false");
    std::fflush(stdout);
  }
  return exit_code;
}

// A marker's name as a file name: letters, digits, '-' and '_' kept, everything else '_'.
std::string file_stem(std::string_view name) {
  std::string out;
  for (const char c : name) {
    const bool plain = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') ||
                       c == '-' || c == '_';
    out.push_back(plain ? c : '_');
  }
  return out.empty() ? std::string("marker") : out;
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
    } else {
      return false;
    }
    if (comma == std::string_view::npos) break;
    text.remove_prefix(comma + 1);
  }
  return true;
}

bool ends_with_exr(std::string_view path) {
  return path.size() > 4 && path.substr(path.size() - 4) == ".exr";
}

// Writes a capture: a PNG picture at `path` exactly as a capture always wrote it, or — when `path`
// ends in .exr — the picture's light there, and every other channel the frame carries beside it
// under the same stem, in `write_capture`'s names and formats: `<stem>.png`, `<stem>.exr` +
// `<stem>.codes.json`, `<stem>.ids.bin` + `<stem>.ids.json`, `<stem>.depth.png`,
// `<stem>.normals.png` — which are also what `render.capture` writes, so one reader serves both.
bool write_shot(const std::string& path, renderer::CapturedFrame& shot, std::string& error) {
  std::string_view name = io::file_name(path);
  const bool exr = ends_with_exr(path);
  if (exr || (name.size() > 4 && name.substr(name.size() - 4) == ".png")) name.remove_suffix(4);
  renderer::CaptureFiles files;
  if (exr || shot.color.empty()) {
    return renderer::write_capture(io::parent_path(path), name, shot, files, error);
  }
  const io::Status status = image::write_png(
      path, shot.width, shot.height, 4, std::span<const u8>(shot.color.data(), shot.color.size()));
  if (status != io::Status::Ok) {
    error = "cannot write " + path + ": " + io::status_name(status);
    return false;
  }
  if (shot.light.empty() && shot.ids.empty() && shot.depth.empty() && shot.normals.empty() &&
      shot.motion.empty()) {
    return true;
  }
  // The picture is written; the rest go through the renderer's writer without it.
  Vector<u8> color = std::move(shot.color);
  shot.color = Vector<u8>{};
  const bool ok = renderer::write_capture(io::parent_path(path), name, shot, files, error);
  shot.color = std::move(color);
  return ok;
}

// `--capture-every n`: whether frame `f` is one of the n-th, and the file it is written to,
// `<capture stem>-<frame>.png` (or .exr) — for a plain offscreen run and a replay alike (T140).
bool capture_this_frame(const Options& options, u32 f) {
  return options.capture_every > 0 && !options.capture.empty() &&
         (f + 1) % options.capture_every == 0;
}
std::string every_frame_path(std::string stem, u32 f) {
  const bool exr = ends_with_exr(stem);
  if (exr || (stem.size() > 4 && stem.substr(stem.size() - 4) == ".png"))
    stem.resize(stem.size() - 4);
  char suffix[16];
  std::snprintf(suffix, sizeof(suffix), "-%05u%s", f, exr ? ".exr" : ".png");
  return stem + suffix;
}

// Waits up to `seconds` for a quiet machine, sampling every five, the way the bench harness's
// `--wait-quiet` does (docs/subsystems/bench.md), and says on stderr which way it ended.
bench::MachineState wait_for_quiet(u32 seconds) {
  bench::MachineState state = bench::sample_machine_state(bench::k_sample_window_ms);
  if (seconds == 0 || bench::is_quiet(state, bench::QuietThresholds{})) return state;
  std::fprintf(stderr, "engine-view: waiting up to %u s for a quiet machine: %s\n", seconds,
               bench::describe(state).c_str());
  const i64 deadline = time::monotonic_ns() + i64{seconds} * 1'000'000'000;
  while (time::monotonic_ns() < deadline) {
    const i64 remaining_ms = (deadline - time::monotonic_ns()) / 1'000'000;
    platform::sleep_ms(
        static_cast<u32>(remaining_ms < 5000 ? (remaining_ms > 0 ? remaining_ms : 0) : 5000));
    state = bench::sample_machine_state(bench::k_sample_window_ms);
    if (bench::is_quiet(state, bench::QuietThresholds{})) {
      std::fprintf(stderr, "engine-view: the machine is quiet\n");
      return state;
    }
  }
  std::fprintf(stderr, "engine-view: still busy after %u s, measuring anyway: %s\n", seconds,
               bench::describe(state).c_str());
  return state;
}

// `--offscreen`, `--benchmark`, `--census`, `--verify-occlusion`, `--marker-captures`: the whole
// run with no window, no surface and no swapchain — the flythrough harness of plan 09 §9.4
// (docs/subsystems/renderer.md, "Scenes, camera paths and flythroughs"; docs/subsystems/apps.md).
//
// **The timed pass keeps frames in flight** exactly as the windowed loop and `render.benchmark`
// do, and reads each frame's own numbers out of `Stats::last` when its slot comes around; it never
// waits on a frame, because a measurement that waited would let the clocks fall between frames and
// measure that. Each repeat starts with `--warmup` frames at the path's first camera, which brings
// the clocks up and gives every repeat the same occlusion history, so a frame's visible pairs can
// be compared across repeats — the summary's `deterministic`.
//
// **Everything that reads back comes after it, untimed**: the census (visible pairs by DAG level
// and mesh, per frame), the occlusion check (every frame drawn twice more, with and without
// occlusion culling, compared pixel for pixel), and the marker captures.
//
// **`--replay-input` offscreen** flies a recorded session instead of a path: one frame per
// `tick_hz / 60` ticks (four at the default 240 Hz), whatever the recording's frame rate was. The
// camera is a function of the ticks alone, so this samples the path the player flew at a steady
// nominal 60 Hz — which is what makes a replay a benchmark of the *path*, repeatable run to run —
// and the markers, the ticks where `marker` was pressed, are drawn afterwards from their own
// cameras, so no frame grouping can move them.
int run_offscreen(Options& options, Interactive& interactive) {
  std::string error;
  const gfx::DeviceOptions device_options = device_options_of(options);
  gfx::Device device;
  view::StartupTrace& startup = view::startup_trace();  // `--startup-trace` (startup.h)
  {
    ENGINE_STARTUP_STAGE("device");
    if (!device.create(device_options, &error)) return unavailable("no Vulkan device", error);
  }
  device.set_lost_handler(view::on_device_lost, &g_report);  // T212 (session_records.h)
  startup.milestone("device");

  int exit_code = 0;
  renderer::SceneData scene_data;
  renderer::ResolvedSettings resolved;
  renderer::ResolvedSettings scene_requested;
  renderer::GpuScene scene;
  jobs::JobSystem page_jobs(
      jobs::JobSystemConfig{.performance_workers = 1, .efficiency_workers = 2});
  view::SessionSoundJobs sound_jobs(page_jobs);  // the world sound's refresh on it (S122)
  renderer::FilePageSource page_source;
  renderer::EarlyPipelines early_resolve;  // R205: started at the scene file, taken at create
  renderer::SceneRenderer view_renderer;
  renderer::ResolvedSettings resolved_off;
  renderer::ResolvedSettings scene_off_requested;
  renderer::GpuScene scene_off;
  renderer::SceneRenderer renderer_off;
  view::CollisionCopy collision_copy;  // T138: before the draw and the walker, which read it
  ViewMedium medium;  // brief-volumetrics: after the renderer, so it unregisters first
  ViewCollisionDraw collision_draw;  // P62: after the renderer, so it unregisters first
  renderer::VisibleCensus census;
#if ENGINE_VIEW_WORLD
  view::ViewWorld view_world;  // a streamed world, when the scene is one (world_view.h)
#endif
  renderer::CameraPath path;
  bool have_path = false;
  u32 frames = 0;
  Vector<scene::FrameRecord> records;
  view::lost_records() = {&records, options.benchmark, nullptr, {}, nullptr, nullptr,
                          true,     nullptr,           nullptr};  // T212, T216
  const view::LostRecordsScope lost_scope;                        // cleared before `records` goes
  scene::FlythroughSummary summary;
  summary.format = "engine.flythrough.v1";
  // The moving ground (renderer::MovingGround, request.h): the dune field's time-lapse when
  // `--time-rate` asks for one, and the rings (`--terrain-rings`) or the world's tiles
  // (`--terrain-tiles`) built round the first camera before the GPU scene reserves their slots —
  // the same object engine-host's `render.*` drives. Its pool is its own, so it never competes with
  // the page reads for a worker.
  renderer::MovingGround ground;
  renderer::TerrainMotion& time_lapse = ground.motion();
  std::string summary_line;  // printed after the teardown, so it is the last thing out
  bench::MachineState machine_start;
  bench::MachineState machine_end;
  bool measured = false;
  bool captured = false;
  f64 timed_seconds = 0.0;
  u64 rendered = 0;
  // A replay is flown once: its frames are a function of its ticks, and a second pass over them
  // would measure the same frames again, which `--repeat` exists to do for a path's.
  const u32 repeats = options.benchmark.empty() || interactive.on ? 1u : options.repeats;
#if ENGINE_VIEW_WATER
  Wading wading;  // brief-water: the water the walker wades in (S63), outliving it
#endif
  view::Walker walker;  // a recorded walk's (walk.h): outlives the session, which points at it
  const WalkerScope walker_scope;  // `g_walker` cleared before the walker goes (S91)
  view::WalkProbe walk_probe;      // the records' `walk` (walk.h)
  view::FlySession session;
#if ENGINE_VIEW_ANIMATION
  // The scene's characters (animation.h): stepped on the replay's tick, from the session's tick
  // observer, or on the frame index without one — the windowed loop's two clocks, so an offscreen
  // replay of a recording animates exactly as the window did.
  std::unique_ptr<AnimatedScene> animated;
  AnimationTicks animation_ticks;
#if ENGINE_VIEW_GAME
  // A game's actors (animation.h `GameActors`): after the world they act on, so they go first.
  view::GameActors game_actors;
  GameActorsScope game_actors_scope;
#endif
#endif
  const u32 tick_hz = interactive.header.params.tick_hz > 0 ? interactive.header.params.tick_hz : 1;
  const u32 ticks_per_frame =
      tick_hz / view::k_frame_index_hz > 0 ? tick_hz / view::k_frame_index_hz : 1u;
  // The clocks (renderer/clocks.h; renderer.md, "One world clock, and the day's length"):
  // offscreen the rates are the flags' for the whole run — the keys are a window's — so a frame's
  // place in the day and in the world is a function of its frame index at the frame index's own
  // sixty a second, and two runs draw the same frames alike. The clock is the renderer's
  // (`frame_clock`), set once the scene is loaded: a sky's `--time-of-day` offset and the day's
  // rate, and the world's rate; frame f's sky at `clock.sky_offset_at(f)`, its world at
  // `clock.world_at(f)`.
  view::SunDay sun;
  view::WorldDay world;
  renderer::FrameClock clock;
  static_assert(view::k_frame_index_hz == renderer::k_frame_hz);
  const auto sun_at = [&](u64 frame_index) { return clock.sky_offset_at(frame_index); };
  // A `--game` replay's frames are drawn on the runner's clocks instead (`game_clock`): the day
  // and the world as the ticks stepped them, so a recording in which `]` or `.` was pressed
  // replays to the sky and the world the live session drew. Without a game they are the frame
  // index's, and the frame draws what it drew.
  const auto set_clocks = [&](renderer::FrameDesc& frame) {
    if (game_clock(sun, world)) {
      frame.sky_time_s = clock.sky_start_s + sun.time_s;
      frame.world_time_s = world.time_s;
    } else {
      frame.sky_time_s = sun_at(frame.frame_index);
      frame.world_time_s = clock.world_at(frame.frame_index);
    }
  };
  do {
    renderer::SceneDesc desc;
    desc.procedural = options.procedural == "shredded-atlas" ? renderer::Procedural::shredded_atlas
                                                             : renderer::Procedural::heightfield;
    desc.lod = options.lod;
    desc.heightfield_grid = options.grid;
    desc.grid_instances = options.grid_instances;
    desc.ddc = options.ddc;
    desc.materials = options.materials;
    desc.cache = options.cache;
    desc.stream = options.settings.stream;
    if (!options.scene.empty()) {
      renderer::SceneFileOptions file_options;
      file_options.overlay = options.overlay;
      file_options.world = options.world;
      file_options.world_instances = options.world_instances;
      renderer::scene_file_options(request_of(options), file_options);  // `--ground-time`
      file_options.live_water = view::live_water_claims(!desc.stream);   // R266
      ENGINE_STARTUP_STAGE_DETAIL("scene file", options.scene);
      if (!renderer::read_scene_file(options.scene, file_options, desc, error)) {
        exit_code = fail("scene", error);
        break;
      }
      read_rules(options, desc);
      renderer::start_early_resolve(early_resolve, device, desc, options.settings,
                                    offscreen_format(options), options.shaders);
    } else {
      desc.meshes.push_back(options.mesh);
    }
    if (options.world && !desc.world.enabled) {
      exit_code = fail("world", "--world streams a scene file's ruins; name one with --scene");
      break;
    }
    // The flags' own conflicts were refused before anything was read; these are the file's.
    if (desc.world.enabled && (options.verify_occlusion || options.animate ||
                               options.morph_animate || options.reference != 0)) {
      exit_code = fail("world",
                       "the scene file's \"world\" block streams its instances between frames, "
                       "which --verify-occlusion, --animate, --morph-animate and --reference do "
                       "not draw");
      break;
    }
    append_player(desc);  // --player: the body at the end of the whole read (player.h)
#if ENGINE_VIEW_ANIMATION
    // ---- the animated world, as the window has it: the clips, then the entities -------------
    {
      ENGINE_STARTUP_STAGE("animation clips");
      if (!view::prepare_animation(animated, desc, animation_options(options), error)) {
        exit_code = fail("clips", error);
        break;
      }
    }
#endif
    keep_game_actors(desc);
    desc.measure_leaves = view::sound_hears_world();  // the leaves only when heard (S112-2)
    {
      ENGINE_STARTUP_STAGE("load scene");
      if (!renderer::load_scene(desc, scene_data, error)) {
        exit_code = fail("mesh", error);
        break;
      }
    }
    startup.milestone("scene_loaded");
    view::attach_solo_scene(scene_data);  // a module-less session hears its crowns (S112-2)
    profiling::TraceStage attach_stage("attach");
    look_overrides(options, scene_data);  // `--sky-disc-scale`
    if (!attach_game_scene(scene_data, error)) {
      exit_code = fail("game", error);
      break;
    }
#if ENGINE_VIEW_ANIMATION
    if (animated &&
        !view::attach_instances(*animated, desc, scene_data, animation_options(options), error)) {
      exit_code = fail("animate", error);
      break;
    }
#endif
    attach_stage.end();
    // The frames' clock: `--time-of-day`'s offset and `--sun-rate`, through the renderer's
    // `frame_clock`, which `render.*`'s `clock` goes through too.
    clock = frames_clock(options, scene_data);
    sun.start(clock.sun_rate);
    world.start(clock.world_rate);
    // The settings against the loaded scene — the page budget's percentage and the morph weights
    // — through the renderer's function, which `render.*` calls too.
    if (!renderer::settings_for(request_of(options), scene_data, options.settings, &error)) {
      exit_code = fail("settings", error);
      break;
    }
    renderer::resolve_settings(options.settings, device.features(), &scene_data, resolved);
    report_device(device, resolved, options.width, options.height);
    const renderer::RenderAvailability availability =
        renderer::check_availability(resolved, device.features());
    if (availability != renderer::RenderAvailability::Ok) {
      exit_code = unavailable(renderer::unavailable_reason(availability, device).c_str(), "");
      break;
    }
    if (options.verify_occlusion && resolved.stream) {
      exit_code = fail("verify-occlusion",
                       "the occlusion check draws the path twice from two uploads of the scene, "
                       "and a streamed scene releases its geometry once the first is made; run "
                       "it without --stream");
      break;
    }
    if (!options.camera_path.empty()) {
      if (!renderer::read_camera_path(options.camera_path,
                                      scene_data.terrain.enabled ? &scene_data.terrain : nullptr,
                                      path, error)) {
        exit_code = fail("camera path", error);
        break;
      }
      have_path = true;
    }
    frames = options.frames != 0 ? options.frames : (have_path ? path.frame_count() : 60u);
    if (interactive.on) {
      // Until the log ends: every tick the recording ran, a frame per `ticks_per_frame` of them.
      const u64 whole = (interactive.header.ticks + ticks_per_frame - 1) / ticks_per_frame;
      frames =
          options.frames != 0 && options.frames < whole ? options.frames : static_cast<u32>(whole);
    }
    // The time-lapse's pool, and the terrain rings or the world's tiles round the first frame's
    // camera: built before the GPU scene, which reserves their slots beside its own meshes and
    // uploads their chunks. A recorded session starts where its header says, not at the path's or
    // the orbit's first camera (the windowed loop says why).
    {
      renderer::Camera first =
          have_path
              ? renderer::camera_path_frame(path, 0, frames)
              : renderer::orbit_camera(scene_data.center, scene_data.radius, options.orbit, 0);
      if (interactive.on) first.position = interactive.header.start.position;
      ENGINE_STARTUP_STAGE("ground prepare");
      if (!ground.prepare(scene_data, resolved, first, &error, false, options.height)) {
        exit_code = fail(ground.stage(), error);
        break;
      }
    }
    view::copy_collision_geometry(scene_data, interactive.on ? &interactive.header.walk : nullptr,
                                  options.collision_draw, collision_copy);  // before create (W51-4)
    {
      ENGINE_STARTUP_STAGE("gpu scene");
      scene_requested = resolved;
      // W51-3: the upload-only streams go inside `create` (the occlusion check's second scene and
      // a streamed scene's page source upload from them later, so neither gives them up early).
      const bool early = !resolved.stream && !options.verify_occlusion;
      if (!scene.create(device, scene_data, resolved, &error, ground.level_set(),
                        early ? &scene_data : nullptr)) {
        exit_code = fail("scene", error);
        break;
      }
      resolved = scene.resolved();
    }
    startup.milestone("gpu_scene");
    view::attach_session_surf(scene.surf_table(), scene_data);  // the surf heard (S113)
    // The occlusion check's second scene is built before a page source could release the host
    // streams it uploads from; streaming and the check were refused together above anyway.
    if (options.verify_occlusion) {
      renderer::RenderSettings off = options.settings;
      off.occlusion = false;
      renderer::resolve_settings(off, device.features(), &scene_data, resolved_off);
      scene_off_requested = resolved_off;
      if (!scene_off.create(device, scene_data, resolved_off, &error)) {
        exit_code = fail("scene", error);
        break;
      }
      resolved_off = scene_off.resolved();
    }
    if (resolved.stream && options.page_source != Options::PageSource::host) {
      std::string why;
      if (!renderer::attach_page_source(scene_data, scene, page_jobs, page_source, &why)) {
        if (options.page_source == Options::PageSource::file) {
          exit_code = fail("page source", why);
          break;
        }
        ENGINE_LOG_INFO(log_view, "geometry pages stream from host memory",
                        log::field("reason", why));
      }
    }
    view::memory_report().take("uploaded", &device, &scene);  // host copy and device both held
    if (!resolved.stream || page_source.valid())  // both uploaded: what nobody reads goes (walk.h)
      view::release_host_geometry(scene_data);
    renderer::SceneRenderer::Desc renderer_desc;
    renderer_desc.page_source = page_source.valid() ? &page_source : nullptr;
    renderer_desc.width = options.width;
    renderer_desc.height = options.height;
    renderer_desc.frames_in_flight = k_frames_in_flight;
    renderer_desc.offscreen = true;
    renderer_desc.shader_manifest = options.shaders;
    renderer_desc.early = &early_resolve;
    renderer_desc.views = renderer::view_set_desc(resolved.settings);
    // An HDR --present-format offscreen: its format and its encode, at the display the settings
    // name (no window, so no display of its own: the flags, the tunables, or 1000 and 200 nits).
    renderer_desc.display = gfx::present_format_encoding(options.present_format);
    if (renderer_desc.display != gfx::DisplayEncoding::Sdr)
      renderer_desc.color_format = gfx::display_encoding_format(renderer_desc.display);
    {
      ENGINE_STARTUP_STAGE("renderer");
      if (!view_renderer.create(device, scene, scene_requested, renderer_desc, &error)) {
        exit_code = fail("renderer", error);
        break;
      }
      if (!start_medium(medium, device, view_renderer, scene_data, options, error)) {
        exit_code = fail("medium", error);  // brief-volumetrics
        break;
      }
      if (!start_collision_draw(collision_draw, device, view_renderer, scene_data, options, error,
                                collision_copy.get())) {
        exit_code = fail("collision-draw", error);  // P62
        break;
      }
      if (!view::live_water_load(scene_data, options.scene, device, view_renderer, &error)) {
        exit_code = fail("live water", error);  // W191 (live_water_view.h)
        break;
      }
    }
    auto camera_at = [&](u32 f) {
      return have_path
                 ? renderer::camera_path_frame(path, f, frames)
                 : renderer::orbit_camera(scene_data.center, scene_data.radius, options.orbit, f);
    };
    // A frame's characters (animation.h, "The clock"). A replay's world was brought up to the
    // session's tick by the tick observer, so its frames only take the matrices as they stand; any
    // other run steps the world on the frame clock first — up to frame f's own step, f + 1, as the
    // window's frame f — and a frame drawn again (a marker, the final capture) steps nothing more.
    // A timed flight draws its characters at rest (`renderer::fly_camera_path` hands the frames
    // no joints), so the passes after it leave them at rest too and the census still compares
    // like with like.
    [[maybe_unused]] const bool timed_flight = !interactive.on && !options.benchmark.empty();
    auto animate_frame = [&]([[maybe_unused]] renderer::FrameDesc& frame,
                             [[maybe_unused]] u64 frame_ticks, bool water_ticks = true) {  // W191
      view::live_water_frame(interactive.on || !water_ticks ? 0 : frame_ticks, clock.world_rate);
#if ENGINE_VIEW_ANIMATION
      if (!animated || timed_flight) return;
      if (!interactive.on) {
        (void)view::advance_animation(*animated, view_renderer, frame.camera, "frames",
                                      view::k_frame_index_hz, frame_ticks);
      }
      view::set_frame_joints(*animated, frame);
#endif
    };
#if ENGINE_VIEW_ANIMATION
    if (animated && timed_flight) {
      std::fprintf(stderr,
                   "engine-view: the flight draws the scene's %u animated instances in their rest "
                   "pose (renderer::fly_camera_path hands its frames no joint matrices); a plain "
                   "offscreen run, a replay and a window animate them\n",
                   animated->instances);
    }
#endif
    // The dune field's time-lapse (`--time-rate`, terrain_time.h): game time advanced a sixtieth
    // of a second of real time a frame — the frame index's clock — and the terrain blended between
    // two evaluated fields every frame. Offscreen, a field the surface has caught up with is waited
    // for, and fields are timed by the dunes' motion alone, so two runs of `--frames N` draw the
    // same pictures on the same frames however fast the machine evaluates.
    {
      ENGINE_STARTUP_STAGE("ground start");
      if (!ground.start(scene, resolved, !options.terrain_async, &error)) {
        exit_code = fail(ground.stage(), error);
        break;
      }
    }
    // A streamed world (world_view.h): its ring round the camera, updated before every frame from
    // that frame's camera. Everything that draws below calls `world_before` first; so does the
    // time-lapse's tick. The world's ring also decides the world's tiles the ground is drawn from.
#if ENGINE_VIEW_WORLD
    if (scene_data.world.enabled || ground.tiles() != nullptr) {
      ENGINE_STARTUP_STAGE("world create");
      if (!view_world.create(scene_data, view_renderer, &error, ground.tiles())) {
        exit_code = fail("world", error);
        break;
      }
      attach_world_to_game(view_world);
      if (!options.world_log.empty() && !view_world.open_log(options.world_log, &error)) {
        exit_code = fail("world-log", error);
        break;
      }
    } else if (!options.world_log.empty() || !options.world_handover.empty()) {
      exit_code = fail("world",
                       "--world-log and --world-handover need a streamed world: --world, "
                       "or a scene file with a \"world\" block");
      break;
    }
    u64 world_tick = 0;
    // `parts`, when given, gets the frame record's `world` parts this turn spent (W82): the world's
    // update and what it did inside it, and the ground's frame.
    auto world_before = [&](const renderer::Camera& camera, WorldStep step, u32 repeat, u32 f,
                            bool recorded, scene::FrameWorld* parts = nullptr) {
      const view::ViewWorld::Mode mode = step == WorldStep::restart ? view::ViewWorld::Mode::Restart
                                         : step == WorldStep::complete
                                             ? view::ViewWorld::Mode::Complete
                                             : view::ViewWorld::Mode::Budgeted;
      // The world first: its ring hands the tile set the tiles it holds, which the time-lapse's
      // frame then asks to rebuild (a world without tiles has no terrain levels, and a terrain
      // with levels and no world has no ring, so the order changes nothing else).
      const view::ViewWorld::Counters then = view_world.counters();
      const bool ok = !view_world.valid() ||
                      view_world.update(camera, world_tick++, mode, repeat, f, recorded, &error);
      const i64 ground_started = time::monotonic_ns();
      time_lapse.frame(1.0 / view::k_frame_index_hz, camera.position);
      if (parts != nullptr) {
        parts->update_ms += view_world.last_update_ms();
        parts->ground_ms += static_cast<f64>(time::monotonic_ns() - ground_started) / 1.0e6;
        view_world.add_parts(then, *parts);
      }
      return ok;
    };
#else
    auto world_before = [&](const renderer::Camera& camera, WorldStep, u32, u32, bool,
                            scene::FrameWorld* parts = nullptr) {
      const i64 ground_started = time::monotonic_ns();
      ground.follow_tiles(camera.position);
      time_lapse.frame(1.0 / view::k_frame_index_hz, camera.position);
      if (parts != nullptr)
        parts->ground_ms += static_cast<f64>(time::monotonic_ns() - ground_started) / 1.0e6;
      return true;
    };
#endif

    if (interactive.on) {
      // ---- a recorded session, flown again ----------------------------------------------------
      // With the recording's walk numbers, on the scene as loaded (walk.h): a recorded walk
      // replays bit for bit over the scene it was recorded on.
      profiling::TraceStage session_stage("session");
      if (!walker.start(interactive.header.walk, tick_hz, scene_data, &error, ground.tile_source(),
                        collision_copy.get())) {
        exit_code = fail("walk", error);
        break;
      }
      walk_probe.start(walker, ground.tile_source());
      walker.set_drawn(drawn_ground(time_lapse, scene_data));
#if ENGINE_VIEW_WATER
      wading.attach(scene_data, walker);  // brief-water: wading (S63; water.md)
#endif
      session.set_walker(&walker);
      g_walker = &walker;  // its doors' leaves drawn (S91)
#if ENGINE_VIEW_GAME
      attach_game(session, clock.sky_start_s, clock.sun_rate, clock.world_rate, scene_data, walker);
#endif
      chain_player(session);  // the body stands before the module's tick (player.h)
      // ABI 7: a replay holds the module to the tick the live session released it at.
      if (interactive.header.game_release_tick != 0)
        game_hold(interactive.header.game_release_tick);
#if ENGINE_VIEW_ANIMATION
      // After the game's observer, which it chains: the world on the replay's tick.
      if (animated) animation_ticks.attach(session, *animated, view_renderer, tick_hz);
#if ENGINE_VIEW_GAME
      if (!attach_game_actors(game_actors, animated.get(), animation_ticks, desc, tick_hz, error)) {
        exit_code = fail("actors", error);
        break;
      }
#endif
#endif
      view::live_water_attach(session, tick_hz, &clock.world_rate);  // W191: as the window's
      if (!session.start(interactive.map, interactive.header, &error)) {
        exit_code = fail("replay", error);
        break;
      }
      session_stage.end();
      // What each frame says about readiness (startup.h), from what the loop already holds.
      const auto readiness = [&]() {
        view::Readiness r;
        r.frame_done = !records.empty();
        r.controllable = !walker.available() || walker.stats().ticks > 0;
        r.collision = !walker.available() || walker.ground_ready();
        r.world_settled = true;
#if ENGINE_VIEW_WORLD
        if (view_world.valid()) {
          const world::UpdateStats& last = view_world.world().last();
          r.world_settled = last.activated == 0 && last.changed == 0 &&
                            last.deferred_promotions == 0 && last.deferred_demotions == 0;
        }
#endif
        if (!records.empty()) {
          const scene::FrameRecord& last = records.back();
          r.pages_settled = last.pending == 0 && last.loads_in_flight == 0;
          r.ground_settled = !last.terrain.has_value() ||
                             (last.terrain->chunks_built == 0 && last.terrain->layout_lag_m == 0.0);
        }
        return r;
      };
      if (!options.benchmark.empty()) {
        const bench::MachineState before = wait_for_quiet(options.wait_quiet_s);
        if (options.require_quiet && !bench::is_quiet(before, bench::QuietThresholds{})) {
          std::fprintf(stderr, "engine-view: the machine is busy, and --require-quiet: %s\n",
                       bench::describe(before).c_str());
          exit_code = k_exit_busy;
          break;
        }
        machine_start = before;
      }
      const u64 end = interactive.header.ticks;
      records.reserve(frames);
      view_renderer.reset_stats();
      PendingFrame pending[k_pending_frames];
      u64 folded = view_renderer.stats().folded;
      u64 submissions = 0;
      u32 cursor = 0;
      i64 previous_start = 0;
      const i64 started = time::monotonic_ns();
      bool ok = true;
      for (u32 f = 0; f < frames; ++f) {
        // `--memory-report`'s first snapshot, between frames and out of their clocks (T168).
        if (view::memory_report().on() && !records.empty()) {
          const i64 paused = view::memory_report().take("first_frame", &device, &scene);
          previous_start += previous_start != 0 ? paused : 0;
          PendingFrame& before = pending[(submissions + k_pending_frames - 1) % k_pending_frames];
          if (paused != 0 && submissions > 0 && before.submission == submissions - 1) {
            before.spans.start += paused;
            before.spans.end += before.spans.end != 0 ? paused : 0;
          }
        }
        const i64 start = time::monotonic_ns();
        const i64 start_cpu = frame_started(pending, submissions, start);  // the last one ends
        view::loop_at(f, session.tick().value);  // T216: where a fault finds the loop
        ENGINE_STARTUP_STAGE("frame");
        profiling::trace_items(f);
        // The record's `world` (W82): this loop's time outside `begin_frame` and `submit_frame`.
        scene::FrameWorld world_parts;
        // A streamed world follows the camera a frame behind: the tail changes between frames, and
        // this frame's camera is only known once its ticks have run, after `begin_frame`.
        if (!world_before(session.camera(), f == 0 ? WorldStep::restart : WorldStep::budgeted, 0, f,
                          true, &world_parts)) {
          ok = false;
          break;
        }
        // The game's props, on a frame a prop changed (game_props.h): a tail change is between
        // frames, like the world's.
        const i64 props_started = time::monotonic_ns();
#if ENGINE_VIEW_WORLD
        if (!hand_over_game_props(&view_world, view_renderer, &error)) {
#else
        if (!hand_over_game_props<void>(nullptr, view_renderer, &error)) {
#endif
          ok = false;
          break;
        }
        const i64 begin_started = time::monotonic_ns();
        world_parts.props_ms = static_cast<f64>(begin_started - props_started) / 1.0e6;
        view_renderer.begin_frame();
        const i64 begun = time::monotonic_ns();
        take_folded(view_renderer, folded, pending, records);
        startup.feed(readiness);  // until the last milestone (startup.h, T211)
        const i64 ready = time::monotonic_ns();
        const u64 before_tick = session.tick().value;
        const u64 to = before_tick + ticks_per_frame < end ? before_tick + ticks_per_frame : end;
        walker.set_drawn(drawn_ground(time_lapse, scene_data));
        poll_game();  // a rebuilt game module, between this frame's ticks and the last's
        walk_probe.begin(time_lapse.recentre_stage());
        const i64 ticks_started = time::monotonic_ns();
        const i64 game_before = game_tick_ns(), sound_before = game_sound_ns();
        cursor = session.run(interactive.log.events(), cursor, SimTick{to});
        world_parts.ticks_ms = static_cast<f64>(time::monotonic_ns() - ticks_started) / 1.0e6;
        world_parts.game_ms = static_cast<f64>(game_tick_ns() - game_before) / 1.0e6;
        world_parts.sound_ms = static_cast<f64>(game_sound_ns() - sound_before) / 1.0e6;
        const scene::FrameWalk walked = walk_probe.end();
        renderer::FrameDesc frame;
        // The session's camera, or with a body worn the eye at its face (P58; player.h).
        frame.camera =
            player_camera(session, session.state(), session.camera(), session.third_person());
        frame.frame_index = session.frame_index();
        view::set_frame_walker(walker, session.walking(), frame.flora);  // the trees' push
#if ENGINE_VIEW_WALK_PHYSICS
        if (collision_draw.draw
                .valid()) {  // P62: the walker's capsule, and its ring round the feet
          scene_collision::DrawCapsule capsule{walker.feet(), walker.params().radius,
                                               walker.params().height};
          collision_draw.draw.set_capsule(session.walking() ? &capsule : nullptr);
        }
#endif
        set_clocks(frame);
        frame.wind = session.wind().live();               // W151: the keys' and the game's wind
        frame.overlay = game_hud_overlay(view_renderer);  // the game's HUD, when it has one
        animate_frame(frame, 0);                          // the ticks above stepped the world
        const i64 before_submit = time::monotonic_ns();
        if (view_renderer.submit_frame(frame, &error) == 0) {
          ok = false;
          break;
        }
        const i64 submitted = time::monotonic_ns();
        PendingFrame& p = pending[submissions % k_pending_frames];
        p.submission = submissions;
        p.frame = f;
        // The loop's spans in its order (renderer::FrameSpans): the host's turn, `begin_frame`, the
        // fold and the readiness, the ticks and the frame's setup, the submission.
        p.spans = renderer::FrameSpans{};
        p.spans.start = start;
        p.start_cpu = start_cpu;
        p.next_cpu = 0;
        p.spans.host_ms = static_cast<f64>(begin_started - start) / 1.0e6;
        p.spans.begin_call_ms = static_cast<f64>(begun - begin_started) / 1.0e6;
        p.spans.fold_ms = static_cast<f64>(ready - begun) / 1.0e6;
        p.spans.ticks_ms = static_cast<f64>(before_submit - ready) / 1.0e6;
        p.spans.submit_ms = static_cast<f64>(submitted - before_submit) / 1.0e6;
        p.spans.end = submitted;
        p.terrain = renderer::frame_terrain(time_lapse);
        p.wind = frame_wind(session, view_renderer);
        p.walk.reset();
        if (walker.available()) p.walk = walked;
        // Everything but `begin_frame` and `submit_frame`, from the top of the loop; its parts were
        // timed above, and what they leave is `other`.
        world_parts.total_ms =
            static_cast<f64>((begin_started - start) + (before_submit - begun)) / 1.0e6;
        world_parts.other_ms =
            world_parts.total_ms - (world_parts.update_ms + world_parts.ground_ms +
                                    world_parts.props_ms + world_parts.ticks_ms);
        p.world = world_parts;
        p.ticks = static_cast<u32>(session.tick().value - before_tick);
        p.time = static_cast<f64>(session.tick().value) / static_cast<f64>(tick_hz);
        p.cpu_ms = static_cast<f64>(time::monotonic_ns() - ready) / 1.0e6;
        p.frame_ms = previous_start != 0 ? static_cast<f64>(start - previous_start) / 1.0e6 : 0.0;
        previous_start = start;
        ++submissions;
        ++rendered;
        // `--capture-every n` (T140): the n-th frame drawn again by the capture, at the ticks it
        // was drawn at, which steps nothing; its submissions counted, so later records still match.
        if (capture_this_frame(options, f)) {
          const u64 drawn = view_renderer.stats().frames;
          renderer::CapturedFrame shot;
          if (!view_renderer.capture(frame, options.capture_channels, shot, &error) ||
              !write_shot(every_frame_path(options.capture, f), shot, error)) {
            error = "capture: " + error;
            ok = false;
            break;
          }
          submissions += view_renderer.stats().frames - drawn;
        }
        // The game ended the run (end_run, or an export that failed): this frame was its last.
        if (game_over()) break;
      }
      if (game_over()) frames = static_cast<u32>(rendered);
      finish_game();
      if (!ok) {
        exit_code = fail("frame", error);
        break;
      }
      // The last frames' numbers fold in when their slots come around again; bring those around
      // with nothing drawn in them, rather than drawing frames nobody asked for. The last frame's
      // interval ends where they start.
      (void)frame_started(pending, submissions, time::monotonic_ns());
      for (u32 d = 0; d < k_frames_in_flight; ++d) {
        view_renderer.begin_frame();
        take_folded(view_renderer, folded, pending, records);
        view_renderer.abort_frame();
      }
      view_renderer.wait_idle();
      timed_seconds = static_cast<f64>(time::monotonic_ns() - started) / 1.0e9;
      if (!options.benchmark.empty()) {
        view_renderer.sample_gpu_memory();
        machine_end = bench::sample_machine_state_after_own_gpu_work(bench::k_sample_window_ms);
        measured = true;
      }
    } else if (!options.benchmark.empty()) {
      // ---- the timed pass -----------------------------------------------------------------
      bench::MachineState before = wait_for_quiet(options.wait_quiet_s);
      if (options.require_quiet && !bench::is_quiet(before, bench::QuietThresholds{})) {
        std::fprintf(stderr, "engine-view: the machine is busy, and --require-quiet: %s\n",
                     bench::describe(before).c_str());
        exit_code = k_exit_busy;
        break;
      }
      machine_start = before;
      renderer::FlightOptions flight_options;
      flight_options.frames = frames;
      flight_options.repeats = repeats;
      flight_options.warmup = options.warmup;
      flight_options.warmup_seconds = static_cast<f64>(options.warmup_seconds);
      flight_options.frames_in_flight = k_frames_in_flight;
      // Path frame f at the clock's `at(f)`: a sky's `--time-of-day` and `--sun-rate`, as below.
      renderer::flight_clock(clock, flight_options);
      // A streamed world updates between frames from each frame's own camera, and starts every
      // repeat over (its first warm-up frame, or its first frame with no warm-up), so the repeats
      // fly the same world.
      // The time-lapse's state as each recorded frame drew it, for its record's `terrain`.
      struct WorldHook {
        decltype(world_before)* before = nullptr;
        bool no_warmup = false;
        const renderer::TerrainMotion* lapse = nullptr;
        Vector<std::optional<scene::FrameTerrain>>* terrain = nullptr;
        u32 frames = 0;
        f64 world_rate = 1.0;  // W191: a path frame's tick of the live water
      };
      Vector<std::optional<scene::FrameTerrain>> terrain_of;
      if (time_lapse.active()) terrain_of.resize(static_cast<usize>(frames) * repeats);
      WorldHook world_hook{&world_before, options.warmup == 0, &time_lapse, &terrain_of,
                           frames,        clock.world_rate};
      view::set_solo_flight_clock(flight_options);
      flight_options.before_frame = [](void* context, const renderer::FlightStep& step,
                                       std::string* why) {
        const auto* hook = static_cast<const WorldHook*>(context);
        const bool first_step =
            step.warmup == 0 || (hook->no_warmup && step.recorded && step.frame == 0);
        const bool ok =
            (*hook->before)(step.camera, first_step ? WorldStep::restart : WorldStep::budgeted,
                            step.repeat, step.frame, step.recorded, step.world);
        view::solo_flight_frame(step);  // the world heard with no module, a tick a frame
        if (ok && !view::live_water_flight(first_step, step.recorded, hook->world_rate, why))
          return false;  // W191: a repeat's water starts again; a path frame owes a tick
        const u32 at = step.repeat * hook->frames + step.frame;
        if (step.recorded && at < hook->terrain->size()) {
          // The record's time-lapse state is the benchmark's, not the frame loop's.
          const renderer::FlightBookkeeping bookkeeping;
          (*hook->terrain)[at] = renderer::frame_terrain(*hook->lapse);
        }
        return ok;
      };
      flight_options.before_frame_context = &world_hook;
      flight_options.measure_world = true;  // the record's `world` (W82)
      renderer::Flight flight;
      if (!renderer::fly_camera_path(view_renderer, path, flight_options, flight, &error)) {
        exit_code = fail("frame", error);
        break;
      }
      records = std::move(flight.records);
      for (scene::FrameRecord& record : records) {
        const u32 at = record.repeat * frames + record.frame;
        if (at < terrain_of.size()) record.terrain = terrain_of[at];
      }
      timed_seconds = flight.seconds;
      summary.measured = std::move(flight.windows);  // T257: the frames a sampler reduces over
      view_renderer.sample_gpu_memory();
      machine_end = bench::sample_machine_state_after_own_gpu_work(bench::k_sample_window_ms);
      rendered = flight.submitted;
      measured = true;

      // ---- the census: the same path again, one frame at a time, each list read back ------
      if (options.census) {
        if (!census.create(device, scene, &error)) {
          exit_code = fail("census", error);
          break;
        }
        // The same warm-up the timed repeats had, so the occlusion history the census starts
        // from is theirs and its visible pairs can be compared with theirs frame by frame.
        bool ok = true;
        for (u32 w = 0; w < options.warmup && ok; ++w) {
          ok = world_before(camera_at(0), w == 0 ? WorldStep::restart : WorldStep::budgeted, 0, 0,
                            false);
          view_renderer.begin_frame();
          renderer::FrameDesc frame;
          frame.camera = camera_at(0);
          frame.frame_index = 0;
          frame.sky_time_s = sun_at(frame.frame_index);
          frame.world_time_s = clock.world_at(frame.frame_index);
          ok = ok && view_renderer.submit_frame(frame, &error) != 0;
        }
        if (options.warmup == 0) ok = world_before(camera_at(0), WorldStep::restart, 0, 0, false);
        view_renderer.wait_idle();
        Vector<Vector<u32>> levels_of(frames);
        Vector<Vector<u32>> meshes_of(frames);
        Vector<Vector<u32>> pixels_of(frames);
        Vector<u32> pairs_of(frames, 0u);
        renderer::CaptureChannels id_channel{
            .color = false, .light = false, .ids = true, .depth = false, .normals = false};
        for (u32 f = 0; f < frames && ok; ++f) {
          renderer::FrameDesc frame;
          frame.camera = camera_at(f);
          frame.frame_index = f;
          frame.sky_time_s = sun_at(frame.frame_index);
          frame.world_time_s = clock.world_at(frame.frame_index);
          if (!world_before(frame.camera, WorldStep::budgeted, 0, f, false)) {
            ok = false;
            break;
          }
          // With pixels the frame is drawn by the capture, which reads the ids back after it;
          // either way it is one frame per camera, as in the timed pass, so the history matches.
          renderer::CapturedFrame shot;
          ok = options.census_pixels ? view_renderer.capture(frame, id_channel, shot, &error)
                                     : view_renderer.render_offscreen(frame, &error);
          ok = ok && census.count(scene_data, scene, view_renderer.stats(), levels_of[f],
                                  meshes_of[f], &error);
          // A capture asked for the ids and given none is an error here, never a null read: the
          // 2026-10-09 gate found that a positional initializer of CaptureChannels had set `light`
          // instead of `ids` once the struct gained a member, and the server crashed at the ids
          // below.
          if (ok && options.census_pixels &&
              shot.ids.size() <
                  static_cast<usize>(shot.width) * shot.height * renderer::k_id_words) {
            error = "census: the capture returned no id buffer";
            ok = false;
          }
          pairs_of[f] = view_renderer.stats().visible_pairs();
          if (ok && options.census_pixels) {
            pixels_of[f].assign(scene_data.parts.size(), 0u);
            const u32 pixels = shot.width * shot.height;
            for (u32 p = 0; p < pixels; ++p) {
              // Through the GPU scene's table, which holds a streamed world's tail as well.
              const u32 mesh = scene.instance_mesh(shot.ids[p * renderer::k_id_words]);
              if (mesh < pixels_of[f].size()) ++pixels_of[f][mesh];
            }
          }
        }
        if (!ok) {
          exit_code = fail("census", error);
          break;
        }
        summary.census = true;
        for (scene::FrameRecord& record : records) {
          if (record.frame >= frames) continue;
          record.levels = levels_of[record.frame];
          record.meshes = meshes_of[record.frame];
          record.pixels = pixels_of[record.frame];
          if (record.repeat == 0 && record.visible_pairs != pairs_of[record.frame])
            ++summary.census_mismatched_frames;
        }
      }
#if ENGINE_VIEW_WORLD
      // ---- a streamed world's handovers: the same path, one frame at a time, untimed ----------
      if (!options.world_handover.empty()) {
        u32 handovers = 0;
        if (!view_world.fly_handovers(path, frames, options.world_handover, handovers, &error)) {
          exit_code = fail("world-handover", error);
          break;
        }
        ENGINE_LOG_INFO(log_view, "world handovers", log::field("changes", handovers),
                        log::field("file", options.world_handover));
      }
#endif
    } else if (!options.verify_occlusion && options.marker_captures.empty()) {
      // ---- a plain offscreen run: the frames, and the last one captured -------------------
      view_renderer.reset_stats();
      u64 last = 0;
      bool shot_failed = false;
      renderer::TemporalChange temporal;
      for (u32 f = 0; f < frames; ++f) {
        if (!world_before(camera_at(f), f == 0 ? WorldStep::restart : WorldStep::budgeted, 0, f,
                          true)) {
          break;
        }
        renderer::FrameDesc frame;
        frame.camera = camera_at(f);
        frame.frame_index = f;
        frame.sky_time_s = sun_at(frame.frame_index);
        frame.world_time_s = clock.world_at(frame.frame_index);
        animate_frame(frame, u64{f} + 1);
        // `--temporal` (R171 leg 4): from its first frame on every frame is drawn by a colour
        // capture and compared with the one before, as displayed.
        if (!options.temporal.empty() && f >= options.temporal_from) {
          renderer::CapturedFrame shot;
          if (!view_renderer.capture(frame, renderer::CaptureChannels{}, shot, &error)) {
            last = 0;
            break;
          }
          temporal.add(shot.color.data(), shot.width, shot.height);
          last = 1;
          ++rendered;
          continue;
        }
        // `--capture-every n`: every n-th frame is drawn by the capture itself, so the picture is
        // that frame's — its camera and, under `--time-rate`, the sand where it stood then.
        if (capture_this_frame(options, f)) {
          renderer::CapturedFrame shot;
          if (!view_renderer.capture(frame, options.capture_channels, shot, &error)) {
            last = 0;
            break;
          }
          if (!write_shot(every_frame_path(options.capture, f), shot, error)) {
            shot_failed = true;
            break;
          }
          last = 1;
          ++rendered;
          continue;
        }
        view_renderer.begin_frame();
        last = view_renderer.submit_frame(frame, &error);
        if (last == 0) break;
        ++rendered;
      }
      if (shot_failed) {
        exit_code = fail("capture", error);
        break;
      }
      if (last == 0) {
        exit_code = fail("frame", error);
        break;
      }
      if (!options.temporal.empty() &&
          io::write_file(options.temporal, temporal.json()) != io::Status::Ok) {
        exit_code = fail("temporal", "cannot write " + options.temporal);
        break;
      }
      view_renderer.wait(last);
      view_renderer.collect_visible();
    }

    // ---- the occlusion check: every frame of the path with and without it --------------------
    if (options.verify_occlusion) {
      renderer::SceneRenderer::Desc off_desc = renderer_desc;
      off_desc.page_source = nullptr;
      off_desc.early = nullptr;  // taken by the first renderer
      if (!renderer_off.create(device, scene_off, scene_off_requested, off_desc, &error)) {
        exit_code = fail("renderer", error);
        break;
      }
      scene::OcclusionCheck check;
      check.frames = frames;
      check.width = view_renderer.width();
      check.height = view_renderer.height();
      check.covered_min = ~u32{0};
      renderer::CaptureChannels channels;
      channels.ids = true;
      channels.depth = true;
      bool ok = true;
      for (u32 f = 0; f < frames && ok; ++f) {
        renderer::FrameDesc frame;
        frame.camera = camera_at(f);
        frame.frame_index = f;
        frame.sky_time_s = sun_at(frame.frame_index);
        frame.world_time_s = clock.world_at(frame.frame_index);
        animate_frame(frame, u64{f} + 1);
        renderer::CapturedFrame a;
        renderer::CapturedFrame b;
        ok = view_renderer.capture(frame, channels, a, &error) &&
             renderer_off.capture(frame, channels, b, &error);
        if (!ok) break;
        u64 surface = 0;
        u64 colour = 0;
        u64 triangle = 0;
        scene::OcclusionFrame differing;
        differing.frame = f;
        differing.lost.assign(scene_data.parts.size(), 0u);
        // A capture is at most 16384 x 16384, so a pixel's first id word fits a u32 index.
        const u32 pixels = a.width * a.height;
        for (u32 p = 0; p < pixels; ++p) {
          u32 pixel_colour = 0;
          for (u32 c = 0; c < 4; ++c)
            pixel_colour += a.color[p * 4 + c] != b.color[p * 4 + c] ? 1u : 0u;
          colour += pixel_colour;
          const u32* ia = &a.ids[p * renderer::k_id_words];
          const u32* ib = &b.ids[p * renderer::k_id_words];
          const bool same_surface = ia[0] == ib[0] && ia[1] == ib[1];
          surface += same_surface ? 0u : 1u;
          triangle += same_surface && ia[2] != ib[2] ? 1u : 0u;
          if (same_surface) continue;
          // Reversed-Z: the larger depth is the nearer surface.
          if (b.depth[p] > a.depth[p]) {
            ++differing.lost_nearer;
          } else if (b.depth[p] < a.depth[p]) {
            ++differing.gained_nearer;
          } else {
            ++differing.tied;
          }
          if (ib[0] < scene_data.instances.size())
            ++differing.lost[scene_data.instances[ib[0]].mesh];
        }
        check.lost_nearer += differing.lost_nearer;
        check.tied += differing.tied;
        check.gained_nearer += differing.gained_nearer;
        check.frames_culled_visible +=
            differing.lost_nearer + differing.gained_nearer > 0 ? 1u : 0u;
        if (surface + colour > 0) {
          differing.surface = static_cast<u32>(surface);
          differing.colour = static_cast<u32>(colour);
          check.differing.push_back(std::move(differing));
        }
        check.frames_differing += surface + colour > 0 ? 1u : 0u;
        check.surface_differences += surface;
        check.colour_differences += colour;
        check.triangle_differences += triangle;
        check.covered_min = a.covered < check.covered_min ? a.covered : check.covered_min;
        check.covered_max = a.covered > check.covered_max ? a.covered : check.covered_max;
      }
      if (!ok) {
        exit_code = fail("verify-occlusion", error);
        break;
      }
      if (check.covered_min == ~u32{0}) check.covered_min = 0;
      summary.occlusion_check = check;
    }

    // ---- a picture of every marker of a replay: the camera after the tick it was pressed on ----
    //
    // Drawn from the marker's own camera and clock (the tick at 60 Hz), after the frames and not
    // among them, so the picture depends on the tick sequence alone — which is what makes two
    // replays' captures the same bytes.
    if (interactive.on && !options.marker_captures.empty()) {
      if (io::make_directories(options.marker_captures) != io::Status::Ok) {
        exit_code = fail("marker-captures", "cannot create " + options.marker_captures);
        break;
      }
      bool ok = true;
      for (const view::FlyMarker& marker : session.trajectory().markers) {
        renderer::FrameDesc frame;
        frame.camera =
            view::fly_view(marker.state, interactive.header.fov_y, interactive.header.znear);
        // With a body worn, the eye at its face for the marker's look, on the pose the replay ended
        // on (P58; player.h).
        frame.camera =
            player_camera(session, marker.state, frame.camera, marker.third_person, marker.tick);
        frame.frame_index = marker.tick * view::k_frame_index_hz / tick_hz;
        frame.sky_time_s = sun_at(frame.frame_index);
        frame.world_time_s = clock.world_at(frame.frame_index);
        animate_frame(frame, 0);  // the pose the replay ended on: the world never steps back
        ok = world_before(frame.camera, WorldStep::complete, 0, 0, false);
        for (u32 k = 0; k < 8 && ok; ++k)
          ok = view_renderer.render_offscreen(frame, &error);
        renderer::CapturedFrame shot;
        ok = ok && view_renderer.capture(frame, options.capture_channels, shot, &error);
        if (!ok) break;
        char name[40];
        std::snprintf(name, sizeof(name), "tick-%07llu%s",
                      static_cast<unsigned long long>(marker.tick),
                      options.capture_exr ? ".exr" : ".png");
        const std::string file = io::join_path(options.marker_captures, name);
        if (!write_shot(file, shot, error)) {
          ok = false;
          break;
        }
      }
      if (!ok) {
        exit_code = fail("marker-captures", error);
        break;
      }
    }
    // ---- a picture of every marker, for the README and the write-up -------------------------
    if (!interactive.on && !options.marker_captures.empty()) {
      if (!have_path) {
        exit_code = fail("marker-captures", "there is no camera path to take markers from");
        break;
      }
      if (io::make_directories(options.marker_captures) != io::Status::Ok) {
        exit_code = fail("marker-captures", "cannot create " + options.marker_captures);
        break;
      }
      bool ok = true;
      for (const renderer::CameraPathMarker& marker : path.markers) {
        const u32 f = renderer::marker_frame(path, marker.frame, frames);
        renderer::FrameDesc frame;
        frame.camera = camera_at(f);
        frame.frame_index = f;
        frame.sky_time_s = sun_at(frame.frame_index);
        frame.world_time_s = clock.world_at(frame.frame_index);
        animate_frame(frame, u64{f} + 1, false);  // W191: a marker steps no water
        // A few frames at the marker's camera first, so a streamed scene has its pages and the
        // occlusion history is this view's, and then the picture — and a streamed world its ring.
        ok = world_before(frame.camera, WorldStep::complete, 0, f, false);
        for (u32 k = 0; k < 8 && ok; ++k)
          ok = view_renderer.render_offscreen(frame, &error);
        renderer::CapturedFrame shot;
        ok = ok && view_renderer.capture(frame, options.capture_channels, shot, &error);
        if (!ok) break;
        char prefix[16];
        std::snprintf(prefix, sizeof(prefix), "%05u-", f);
        const std::string file =
            io::join_path(options.marker_captures, std::string(prefix) + file_stem(marker.name) +
                                                       (options.capture_exr ? ".exr" : ".png"));
        if (!write_shot(file, shot, error)) {
          ok = false;
          break;
        }
      }
      if (!ok) {
        exit_code = fail("marker-captures", error);
        break;
      }
    }
    if (!options.capture.empty()) {
      renderer::FrameDesc frame;
      frame.camera = camera_at(frames > 0 ? frames - 1 : 0);
      frame.frame_index = frames > 0 ? frames - 1 : 0;
      if (interactive.on) {  // where the replay ended
        frame.camera =
            player_camera(session, session.state(), session.camera(), session.third_person());
        frame.frame_index = session.frame_index();
      }
      set_clocks(frame);
      frame.overlay = game_hud_overlay(view_renderer);
      animate_frame(frame, frame.frame_index + 1);  // the last frame's pose
      renderer::CapturedFrame shot;
      if (!world_before(frame.camera, WorldStep::complete, 0, static_cast<u32>(frame.frame_index),
                        false) ||
          !view_renderer.capture(frame, options.capture_channels, shot, &error)) {
        exit_code = fail("capture", error);
        break;
      }
      if (!write_shot(options.capture, shot, error)) {
        exit_code = fail("capture", error);
        break;
      }
      captured = true;
    }
  } while (false);

  // ---- the summary: what was measured, on what, beside what ---------------------------------
  if (exit_code == 0) {
    // A replay's "path" is its log: the file's bytes name what was flown, as a path file's do.
    const std::string path_name =
        interactive.on ? options.replay_input : (have_path ? path.name : std::string());
    const u64 path_hash = interactive.on ? interactive.log_hash : (have_path ? path.hash : 0);
    describe_run(scene_data, options, path_name, path_hash, resolved, view_renderer, scene,
                 summary);
    if (resolved.csm) {
      const auto& stats = view_renderer.stats();
      std::fprintf(
          stderr,
          "engine-view: shadow cascade summary c0=%u c1=%u c2=%u c3=%u "
          "pool_used_bytes=%llu overflow_entries=%u overflow_bytes=%llu\n",
          stats.shadow_pairs_per_cascade[0], stats.shadow_pairs_per_cascade[1],
          stats.shadow_pairs_per_cascade[2], stats.shadow_pairs_per_cascade[3],
          static_cast<unsigned long long>(u64{stats.deform_vertices} * 3 * sizeof(f32)),
          stats.deform_overflow_entries,
          static_cast<unsigned long long>(u64{stats.deform_overflow_vertices} * 3 * sizeof(f32)));
    }
    // The far forest (renderer.md, "The far forest"): what the load built and what the last
    // hand-off draws of it, one line beside the cascades' for a measurement to quote.
    if (!scene_data.far_forest.empty()) {
      const renderer::FarForestData& far = scene_data.far_forest;
      const renderer::FarForestHandOff& handoff = view_renderer.far_forest();
      u64 drawn_pairs = 0;
      u64 drawn_triangles = 0;
      for (u32 t = 0; t < far.tiles.size(); ++t) {
        if (!handoff.drawn(t)) continue;
        drawn_pairs += scene_data.parts[far.tiles[t].mesh].cluster_count;
        drawn_triangles += far.tiles[t].triangles;
      }
      std::fprintf(stderr,
                   "engine-view: far forest tiles=%u trees=%u meshes=%u triangles=%llu "
                   "pairs=%llu small=%u heavy=%u untextured=%u hits=%u misses=%u build_ms=%.1f "
                   "drawn_tiles=%u drawn_pairs=%llu drawn_triangles=%llu\n",
                   far.stats.tiles, far.stats.trees, far.stats.meshes,
                   static_cast<unsigned long long>(far.stats.triangles),
                   static_cast<unsigned long long>(far.stats.clusters), far.stats.skipped_small,
                   far.stats.skipped_heavy, far.stats.skipped_textures, far.stats.cache_hits,
                   far.stats.cache_misses, far.stats.build_ms, handoff.drawn_count(),
                   static_cast<unsigned long long>(drawn_pairs),
                   static_cast<unsigned long long>(drawn_triangles));
    }
    summary.device = device.adapter().name;
    summary.frames = frames;
    summary.repeats = measured ? repeats : 0;
    summary.warmup = measured && !interactive.on ? options.warmup : 0;
#if ENGINE_VIEW_WORLD
    if (view_world.valid()) summary.world = view_world.summary_json();
#endif
    time_lapse.finish();
    summary.time_lapse = renderer::time_lapse_summary(time_lapse, view_renderer.stats(), scene);
    // The day where the last frame drew it: the path's last frame, or where the replay ended —
    // the frame the final --capture draws too; a game's is its runner's.
    if (!game_clock(sun, world)) {
      const u64 last = interactive.on ? session.frame_index() : (frames > 0 ? frames - 1 : 0u);
      sun.time_s = sun_at(last);
      world.time_s = clock.world_at(last);
    }
    summary.sun =
        renderer::sun_summary(resolved.settings, day_state(sun, world), view_renderer.stats());
    summary.medium = medium_summary(medium, view_renderer.stats());  // brief-volumetrics
    summary.flora = flora_summary(view_renderer.scene());
    summary.live_water = view::live_water_summary();  // W191: null without a domain
    if (interactive.on) summary.interactive = interactive_summary(interactive, session, options);
#if ENGINE_VIEW_ANIMATION
    if (animated) summary.animation = view::animation_summary(*animated, rendered);
#endif
    if (measured) {
      renderer::summarize_frames(
          std::span<const scene::FrameRecord>(records.data(), records.size()), frames, repeats,
          path, summary);
      summary.seconds = timed_seconds;
      summary.wall_ms_per_frame =
          frames > 0 ? timed_seconds * 1000.0 / (static_cast<f64>(frames) * repeats) : 0.0;
      const renderer::Stats& stats = view_renderer.stats();
      summary.gpu_memory_used_mib = stats.gpu_memory.used_mib;
      summary.gpu_memory_budget_mib = stats.gpu_memory.budget_mib;
      JsonValue machine = JsonValue::object();
      machine.set("start", bench::machine_state_json(machine_start));
      machine.set("end", bench::machine_state_json(machine_end));
      summary.machine_state = std::move(machine);
      summary.quiet =
          bench::is_quiet(bench::worst_of(machine_start, machine_end), bench::QuietThresholds{});
    }
    summary.load =
        view::with_micromaps(load_summary(scene_data.load, device, early_resolve), scene);  // R207
    summary.runs = g_report.runs = renderer::runs_summary(view_renderer.stats());  // T216
    if (startup.on()) {
      std::string why;
      summary.startup = startup.finish(&why);
      if (!why.empty()) std::fprintf(stderr, "engine-view: --startup-trace: %s\n", why.c_str());
    }
    view::memory_report().take("exit", &device, &scene);
    summary.memory = view::memory_report().block();
    summary_line = write_json(schema::to_json(summary), JsonWriteOptions{.pretty = false});
    if (!options.benchmark.empty()) {
      const io::Status status = view::write_benchmark(
          options.benchmark, std::span<const scene::FrameRecord>(records.data(), records.size()),
          summary_line);
      if (status != io::Status::Ok) {
        exit_code = fail("benchmark", std::string("cannot write ") + options.benchmark + ": " +
                                          io::status_name(status));
      }
    }
  }
  // `--report`: the frames as the records have them, the walk, and the summary as printed.
  for (const scene::FrameRecord& r : records) {
    g_report.frames.add(r.frame_ms);
    g_report.long_frames.add(r);  // a no-op unless --report (T212)
  }
  if (interactive.on) report_walk(session);
  g_report.summary_line = summary_line;
  if (g_report.reason.empty() && exit_code == 0)
    g_report.reason = interactive.on ? "session" : "frames";
  census.destroy();
#if ENGINE_VIEW_WORLD
  view_world.close_log();  // the summary line, while the world it summarizes is still whole
#endif
#if ENGINE_VIEW_VOLUMETRICS
  medium.pass.destroy();  // brief-volumetrics: its frame pass and buffers, before the renderer
#endif
#if ENGINE_VIEW_WALK_PHYSICS
  collision_draw.draw.destroy();  // P62: its frame pass and buffers, before the renderer
#endif
  renderer_off.destroy();
  view::live_water_end(view_renderer);  // W191: its frame step and buffers, before the renderer
  view_renderer.destroy();
  early_resolve.destroy();  // before the device it was made on
  page_source.destroy();
  scene_off.destroy();
  scene.destroy();
  device.destroy();
  if (exit_code == 0) {
    // Everything bound for stderr first — the note a plain run's readers look for, the busy
    // caveat, and anything the teardown above logged — and the summary line last and whole, as
    // the windowed path does and for the same reason.
    if (!measured) {
      std::fprintf(stderr, "engine-view: offscreen, %llu frames, captured %s\n",
                   static_cast<unsigned long long>(rendered), captured ? "yes" : "no");
    } else {
      (void)bench::warn_if_busy(bench::worst_of(machine_start, machine_end),
                                bench::QuietThresholds{}, stderr);
    }
    view::print_solo_summary();  // a module-less run's sound lines: stderr's, so before the summary
    std::printf("%s\n", summary_line.c_str());
    std::fflush(stdout);
  }
  return exit_code;
}

// ---- the window's load (apps.md, "The loading presentation"; loading.h; roadmap W79) -----------
//
// **The main thread never stops pumping.** The load's CPU stages run on a load thread the main
// thread does not join until they are done, and the main thread pumps the window's messages every
// few milliseconds and presents a loading frame at `k_loading_hz`; the stages that have to run on
// the device's thread stay on it, and pump between their slices through the progress record's pump
// (`profiling::progress_set_pump`): every stage that begins or ends on the main thread, and every
// `progress_pump()` inside a long one. `--load-on-main` keeps the load as it was, to measure it.
constexpr i64 k_loading_frame_ns = 1'000'000'000 / 30;  // the loading frames' rate, 30 Hz
constexpr i64 k_loading_poll_ns = 5'000'000;            // the main thread's look while it waits
// `player_controllable`'s rung in `view::k_startup_milestones` (and `hotload::GameMilestone`): a
// module asking for a later one is held; asking for it or an earlier one changes nothing.
constexpr u32 k_controllable_rung = 5;

// The plan's file (loading.h): keyed by what is loaded — the scene file or the mesh as named, and
// the switches that decide which stages run — under the derived-data root; none with `--no-cache`.
std::string window_load_plan_path(const Options& options) {
  if (!options.cache) return {};
  const std::string ddc =
      options.ddc.empty() ? geometry::find_ddc_root(platform::executable_directory()) : options.ddc;
  if (ddc.empty()) return {};
  std::string what = options.scene.empty() ? options.mesh : options.scene;
  what += '|';
  what += options.procedural;
  if (options.world) what += "|world";
  if (options.animate) what += "|animate";
  return view::progress_plan_path(ddc, hash_bytes(what.data(), what.size()));
}

struct WindowLoad {
  window::Window* window = nullptr;
  view::LoadingPresenter presenter;
  view::LoadingOverlay overlay;  // the default line and bar
#if ENGINE_VIEW_GAME
  view::GameHudOverlay game_hud;  // a module's own loading HUD, through the presenter
#endif
  renderer::OverlayDrawData data;
  bool show = true;         // the default's line and bar (--no-loading-overlay: cleared frames)
  bool game_draws = false;  // the module exports game_loading
  bool in_job = false;
  i64 started_ns = 0;
  i64 last_pump_ns = 0;
  i64 last_present_ns = 0;
  i64 longest_gap_ns = 0;      // between two pumps, from the first to the hand-over
  i64 longest_job_gap_ns = 0;  // the same while the load thread ran
  char longest_gap_stage[profiling::k_progress_name_bytes] = {};
  u64 pumps = 0;
  u64 job_pumps = 0;
  u64 events = 0;  // the window's own messages, as `poll` handed them over
  u64 frames = 0;
  i64 overlay_ns = 0;  // building and presenting the loading frames
  i64 job_ns = 0;
  bool quit = false;
  bool resized = false;
  i32 focus = 0;  // the last focus change while loading: 1 gained, -1 lost
  bool failed = false;
  std::string error;

  static void pump_fn(void* self) { static_cast<WindowLoad*>(self)->pump(); }

  void pump() {
    const i64 now = time::monotonic_ns();
    if (last_pump_ns != 0) {
      const i64 gap = now - last_pump_ns;
      if (gap > longest_gap_ns) {
        longest_gap_ns = gap;
        profiling::LoadProgress p;
        profiling::progress_read(p);
        std::memcpy(longest_gap_stage, p.stage, sizeof(longest_gap_stage));
      }
      if (in_job && gap > longest_job_gap_ns) longest_job_gap_ns = gap;
    }
    last_pump_ns = now;
    ++pumps;
    if (in_job) ++job_pumps;
    window::Event event;
    while (window->poll(event)) {
      ++events;
      switch (event.kind) {
        case window::EventKind::Quit:
        case window::EventKind::CloseRequested: quit = true; break;
        case window::EventKind::Resized: resized = true; break;
        case window::EventKind::FocusGained: focus = 1; break;
        case window::EventKind::FocusLost: focus = -1; break;
        default: break;  // keys and the pointer mean nothing until the session starts
      }
    }
    if (presenter.valid() && !failed && now - last_present_ns >= k_loading_frame_ns) {
      last_present_ns = now;
      present();
    }
  }

  void present() {
    const i64 start = time::monotonic_ns();
    profiling::LoadProgress p;
    profiling::progress_read(p);
    const u32 w = presenter.width();
    const u32 h = presenter.height();
    const renderer::OverlayDrawData* drawn = nullptr;
#if ENGINE_VIEW_GAME
    if (game_draws) drawn = game_loading_overlay(game_hud, w, h, presenter, data);
#endif
    if (!game_draws && show) {
      if (overlay.build(p, w, h, g_hud_display_scale, presenter, data, error)) {
        drawn = data.commands.empty() ? nullptr : &data;
      } else {
        failed = true;
      }
    }
    if (!failed &&
        !presenter.present(drawn, window->pixel_width(), window->pixel_height(), &error)) {
      failed = true;
    }
    if (failed) {
      std::fprintf(stderr, "engine-view: the loading frames stop: %s\n", error.c_str());
    } else {
      ++frames;
    }
    overlay_ns += time::monotonic_ns() - start;
  }

  // Runs `work` on a load thread, pumping until it is done (or on this thread, as before, with
  // `on_main`). The work must not touch the window.
  template <class F>
  bool run(bool on_main, F&& work) {
    if (on_main) return work();
    std::atomic<bool> done{false};
    bool ok = false;
    const i64 start = time::monotonic_ns();
    in_job = true;
    std::thread job([&] {
      ok = work();
      done.store(true, std::memory_order_release);
    });
    while (!done.load(std::memory_order_acquire)) {
      pump();
      std::this_thread::sleep_for(std::chrono::nanoseconds(k_loading_poll_ns));
    }
    job.join();
    in_job = false;
    job_ns += time::monotonic_ns() - start;
    pump();
    return ok;
  }

  JsonValue summary_json(bool on_main) const {
    JsonValue out = JsonValue::object();
    out.set("on_main", on_main);
    out.set("overlay", game_draws ? "game" : show ? "default" : "none");
    out.set("pumps", pumps);
    out.set("job_pumps", job_pumps);
    out.set("events", events);
    out.set("frames", frames);
    out.set("longest_gap_ms", static_cast<f64>(longest_gap_ns) / 1.0e6);
    out.set("longest_gap_stage", std::string(longest_gap_stage));
    out.set("longest_job_gap_ms", static_cast<f64>(longest_job_gap_ns) / 1.0e6);
    out.set("job_ms", static_cast<f64>(job_ns) / 1.0e6);
    out.set("overlay_ms_per_frame",
            frames > 0 ? static_cast<f64>(overlay_ns) / 1.0e6 / static_cast<f64>(frames) : 0.0);
    return out;
  }
};

int run_view(int argc, char** argv);

}  // namespace

// `--dump-action-map`: the map as `ActionMap::to_json` writes it — so the file loads back through
// `--input-map`, which ignores the keys added here — with its `hash` (the number a recording's
// header carries, `InputLog::map_hash`), the same as a hex string for tools whose JSON numbers are
// doubles, the revision of engine-view's own map it is (0 for a map of the caller's), and where it
// came from. No window, no device.
int dump_action_map(const Options& options) {
  input::ActionMap map = view::default_fly_map();
  u32 revision = view::k_fly_map_revision;
  std::string source = "engine-view";
  if (!options.input_map.empty()) {
    std::string text;
    JsonValue value;
    std::string error;
    if (io::read_file(options.input_map, text) != io::Status::Ok) {
      std::fprintf(stderr, "engine-view: --dump-action-map: cannot read %s\n",
                   options.input_map.c_str());
      return 1;
    }
    if (const JsonParseResult parsed = parse_json(text, value); !parsed.ok) {
      std::fprintf(stderr, "engine-view: --dump-action-map: %s: %s\n", options.input_map.c_str(),
                   std::string(parsed.message).c_str());
      return 1;
    }
    map = input::ActionMap{};
    if (!map.from_json(value, &error)) {
      std::fprintf(stderr, "engine-view: --dump-action-map: %s\n", error.c_str());
      return 1;
    }
    revision = 0;
    source = options.input_map;
  }
  JsonValue out = map.to_json();
  const u64 hash = map.hash();
  char hex[24];
  std::snprintf(hex, sizeof(hex), "%016llx", static_cast<unsigned long long>(hash));
  out.set("hash", hash);
  out.set("hash_hex", std::string_view(hex));
  out.set("revision", revision);
  out.set("source", source);
  const io::Status status = io::write_file(
      options.dump_action_map, write_json(out, JsonWriteOptions{.pretty = true}) + "\n");
  if (status != io::Status::Ok) {
    std::fprintf(stderr, "engine-view: --dump-action-map: cannot write %s (%s)\n",
                 options.dump_action_map.c_str(), std::string(io::status_name(status)).c_str());
    return 1;
  }
  JsonValue line = JsonValue::object();
  line.set("action_map", options.dump_action_map);
  line.set("hash", hash);
  line.set("hash_hex", std::string_view(hex));
  line.set("revision", revision);
  std::printf("%s\n", write_json(line, JsonWriteOptions{.pretty = false}).c_str());
  return 0;
}

int main(int argc, char** argv) {
  engine::platform::require_cpu_baseline();       // ADR-0031, first statement
  g_main_ns = engine::profiling::trace_now_ns();  // `--startup-trace`'s "main" milestone
  const int code = run_view(argc, argv);
  // A run that ended before its summary still writes its trace, as far as it got (startup.h).
  (void)engine::view::startup_trace().finish(nullptr);
  // `--report`: written whichever way the run ended, as long as the process can still write.
  if (!g_report.path.empty()) {
    g_report.exit_code = code;
    if (g_report.reason.empty()) g_report.reason = code == 0 ? "done" : "error";
    std::string error;
    if (!view::write_report(g_report, &error))
      std::fprintf(stderr, "engine-view: report: %s\n", error.c_str());
    else
      std::fprintf(stderr, "engine-view: the report is in %s\n", g_report.path.c_str());
  }
  (void)engine::platform::set_crash_hook(nullptr, nullptr, 0);  // T216 L1: exit faults die at once
  return code;
}

namespace {

int run_view(int argc, char** argv) {
  Options options;
  for (int i = 1; i < argc; ++i) {
    const std::string_view a = argv[i];
    std::string value;
    if (a == "--help" || a == "-h") {
      std::fputs(k_usage, stdout);
      return 0;
    } else if (a == "--version") {
      // The build stamp (cmake/EngineBuildStamp.cmake), which tools/e10-harness.ps1 checks
      // before it measures anything with this binary. No window, no device.
      std::printf("{\"tool\":\"engine-view\",\"commit\":\"%s\",\"dirty\":%s}\n",
                  engine::build_stamp::commit(), engine::build_stamp::dirty() ? "true" : "false");
      return 0;
    } else if (a == "--width" || a == "--height" || a == "--frames" || a == "--adapter" ||
               a == "--grid" || a == "--grid-instances" || a == "--deform-pool-mib" ||
               a == "--rt-budget-mib" || a == "--capture-every" || a == "--temporal-from") {
      if (!next_value(argc, argv, i, a, value)) return k_exit_usage;
      u32 n = 0;
      if (!parse_u32(value, n)) {
        std::fprintf(stderr, "engine-view: %.*s expects a number\n", static_cast<int>(a.size()),
                     a.data());
        return k_exit_usage;
      }
      if (a == "--width") options.width = n;
      if (a == "--height") options.height = n;
      if (a == "--frames") options.frames = n;
      if (a == "--capture-every") options.capture_every = n;
      if (a == "--temporal-from") options.temporal_from = n;
      if (a == "--adapter") options.adapter = n;
      if (a == "--grid") options.grid = n;
      if (a == "--grid") options.procedural_given = true;
      if (a == "--grid-instances") options.grid_instances = n;
      // The flag is mebibytes, the setting kibibytes: a caller of the module may want a finer
      // budget than a whole MiB (and a test needs one), while a person at a command line does not.
      if (a == "--deform-pool-mib") options.settings.deform_pool_kib = n * 1024;
      if (a == "--rt-budget-mib") options.settings.rt_budget_mib = n;
    } else if (a == "--time-rate") {
      if (!next_value(argc, argv, i, a, value)) return k_exit_usage;
      char* end = nullptr;
      const double v = std::strtod(value.c_str(), &end);
      if (end == value.c_str() || *end != '\0' || !(v >= 0.0) || v > 1.0e9) {
        std::fprintf(stderr,
                     "engine-view: --time-rate expects game seconds per real second, "
                     "0 to 1e9\n");
        return k_exit_usage;
      }
      options.settings.time_rate = v;
      options.time_rate_given = true;  // a restored game state's rate does not override it
    } else if (a == "--terrain-rings") {
      options.settings.terrain_rings = true;
    } else if (a == "--terrain-tiles") {
      options.settings.terrain_tiles = true;
    } else if (a == "--terrain-far") {
      if (!next_value(argc, argv, i, a, value)) return k_exit_usage;
      u32 n = 0;
      if (!parse_u32(value, n) || n > renderer::k_max_far_levels) {
        std::fprintf(stderr, "engine-view: --terrain-far expects 0 to %u far levels\n",
                     renderer::k_max_far_levels);
        return k_exit_usage;
      }
      options.settings.terrain_far_levels = static_cast<i32>(n);
    } else if (a == "--terrain-far-ratio") {
      if (!next_value(argc, argv, i, a, value)) return k_exit_usage;
      u32 n = 0;
      // 0 is the setting's own "no override" (the error rule, the tunable, or ratio four), which
      // the wire's terrain_far_ratio takes too (request.cpp); until T78 the flag refused it.
      if (!parse_u32(value, n) || n > 128) {
        std::fprintf(stderr, "engine-view: --terrain-far-ratio expects 0 (no override) to 128\n");
        return k_exit_usage;
      }
      options.settings.terrain_far_ratio = n;
    } else if (a == "--terrain-far-error-px" || a == "--terrain-far-error-per-m") {
      if (!next_value(argc, argv, i, a, value)) return k_exit_usage;
      f32 v = 0.0f;
      if (!parse_f32_zero_ok(value, v) || !std::isfinite(v) || v > 1024.0f) {
        std::fprintf(stderr, "engine-view: %.*s expects 0 to 1024\n", static_cast<int>(a.size()),
                     a.data());
        return k_exit_usage;
      }
      if (a == "--terrain-far-error-px")
        options.settings.terrain_far_error_px = v;
      else
        options.settings.terrain_far_error_per_m = v;
    } else if (a == "--lod" || a == "--sw-px" || a == "--orbit" || a == "--deform-amplitude") {
      if (!next_value(argc, argv, i, a, value)) return k_exit_usage;
      f32 px = 0.0f;
      if (!parse_f32(value, px)) {
        std::fprintf(stderr, "engine-view: %.*s expects a positive number\n",
                     static_cast<int>(a.size()), a.data());
        return k_exit_usage;
      }
      (a == "--lod"     ? options.settings.lod_px
       : a == "--sw-px" ? options.settings.sw_px
       : a == "--orbit" ? options.orbit
                        : options.settings.deform_amplitude) = px;
    } else if (a == "--side-yaw" || a == "--panini-d" || a == "--peripheral-lod" ||
               a == "--warmup-seconds" || a == "--foliage-lod" || a == "--lod-fade") {
      if (!next_value(argc, argv, i, a, value)) return k_exit_usage;
      f32 v = 0.0f;
      if (!parse_f32_zero_ok(value, v)) {
        std::fprintf(stderr, "engine-view: %.*s expects a number that is not negative\n",
                     static_cast<int>(a.size()), a.data());
        return k_exit_usage;
      }
      if (a == "--side-yaw") options.settings.side_yaw = radians(v);
      if (a == "--panini-d") options.settings.panini_d = v;
      if (a == "--peripheral-lod") options.settings.peripheral_lod = v;
      if (a == "--warmup-seconds") options.warmup_seconds = v;
      if (a == "--foliage-lod") options.settings.foliage_px = v;
      if (a == "--lod-fade") options.settings.lod_fade = v;
    } else if (a == "--views") {
      if (!next_value(argc, argv, i, a, value)) return k_exit_usage;
      if (!renderer::parse_view_layout(value, options.settings.views)) {
        std::fprintf(stderr, "engine-view: --views expects single, surround3, or panini\n");
        return k_exit_usage;
      }
    } else if (a == "--deform") {
      if (!next_value(argc, argv, i, a, value)) return k_exit_usage;
      if (!renderer::parse_deform_mode(value, options.settings.deform,
                                       options.settings.deform_kind)) {
        std::fprintf(stderr, "engine-view: --deform expects none, identity, wave, or lattice\n");
        return k_exit_usage;
      }
    } else if (a == "--morph") {
      if (!next_value(argc, argv, i, a, value)) return k_exit_usage;
      if (value.find('=') == std::string_view::npos) {
        std::fprintf(stderr, "engine-view: --morph expects <name|index>=<weight>\n");
        return k_exit_usage;
      }
      options.morph_requests.push_back(std::string(value));
    } else if (a == "--morph-animate") {
      // Optional value, read the way `--animate`'s is: a following argument is the clip unless it
      // is another flag.
      options.morph_animate = true;
      if (i + 1 < argc && std::string_view(argv[i + 1]).substr(0, 2) != "--")
        options.morph_clip = argv[++i];
    } else if (a == "--static-shape-kib") {
      if (!next_value(argc, argv, i, a, value)) return k_exit_usage;
      if (!parse_u32(value, options.settings.static_shape_kib)) {
        std::fprintf(stderr, "engine-view: --static-shape-kib expects a number\n");
        return k_exit_usage;
      }
    } else if (a == "--anim-lod") {
      if (!next_value(argc, argv, i, a, value)) return k_exit_usage;
      if (value != "on" && value != "off") {
        std::fprintf(stderr, "engine-view: --anim-lod expects on or off\n");
        return k_exit_usage;
      }
      options.anim_lod = value == "on";
    } else if (a == "--anim-lod-scale") {
      if (!next_value(argc, argv, i, a, value)) return k_exit_usage;
      if (!parse_f32(value, options.anim_lod_scale)) {
        std::fprintf(stderr, "engine-view: --anim-lod-scale expects a positive number\n");
        return k_exit_usage;
      }
    } else if (a == "--anim-speed") {
      if (!next_value(argc, argv, i, a, value)) return k_exit_usage;
      if (!parse_f32(value, options.anim_speed)) {
        std::fprintf(stderr, "engine-view: --anim-speed expects a positive number\n");
        return k_exit_usage;
      }
    } else if (a == "--animate") {
      // The one flag whose value is optional: `--animate` plays the skin's first clip and
      // `--animate Run` names one. A following argument is the clip unless it is another flag,
      // which is what lets `--animate --frames 6` mean what it reads as.
      options.animate = true;
      if (i + 1 < argc && std::string_view(argv[i + 1]).substr(0, 2) != "--")
        options.clip = argv[++i];
    } else if (a == "--reference" || a == "--bounces" || a == "--spp-batch") {
      if (!next_value(argc, argv, i, a, value)) return k_exit_usage;
      u32 n = 0;
      if (!parse_u32(value, n)) {
        std::fprintf(stderr, "engine-view: %.*s expects a number\n", static_cast<int>(a.size()),
                     a.data());
        return k_exit_usage;
      }
      if (a == "--reference") options.reference = n;
      if (a == "--bounces") options.bounces = n;
      if (a == "--spp-batch") options.spp_batch = n;
    } else if (a == "--finest") {
      options.finest = true;
    } else if (a == "--rt-templates") {
      options.settings.rt_templates = true;
    } else if (a == "--stream") {
      options.settings.stream = true;
    } else if (a == "--page-budget" || a == "--upload-budget") {
      if (!next_value(argc, argv, i, a, value)) return k_exit_usage;
      u32 n = 0;
      if (!parse_u32(value, n)) {
        std::fprintf(stderr, "engine-view: %.*s expects a number\n", static_cast<int>(a.size()),
                     a.data());
        return k_exit_usage;
      }
      // Mebibytes for the residency budget and kibibytes for the per-frame upload, because that is
      // the scale each one is thought about at: a budget is a fraction of a scene and an upload is
      // a fraction of a frame.
      options.settings.stream = true;
      if (a == "--page-budget") options.settings.page_budget_bytes = u64{n} * 1024 * 1024;
      if (a == "--upload-budget") options.settings.upload_budget_bytes = n * 1024;
    } else if (a == "--page-budget-pct") {
      if (!next_value(argc, argv, i, a, value)) return k_exit_usage;
      u32 n = 0;
      if (!parse_u32(value, n) || n == 0 || n > 100) {
        std::fprintf(stderr, "engine-view: --page-budget-pct expects 1..100\n");
        return k_exit_usage;
      }
      options.page_budget_pct = n;
      options.settings.stream = true;
    } else if (a == "--page-source") {
      if (!next_value(argc, argv, i, a, value)) return k_exit_usage;
      if (value == "auto") {
        options.page_source = Options::PageSource::automatic;
      } else if (value == "file") {
        options.page_source = Options::PageSource::file;
      } else if (value == "host") {
        options.page_source = Options::PageSource::host;
      } else {
        std::fprintf(stderr, "engine-view: --page-source expects auto, file, or host\n");
        return k_exit_usage;
      }
      options.settings.stream = true;
    } else if (a == "--fly") {
      // Three values: the distance to start at, the distance to end at, and how many steps.
      std::string to_text;
      std::string steps_text;
      if (!next_value(argc, argv, i, a, value) || !next_value(argc, argv, i, a, to_text) ||
          !next_value(argc, argv, i, a, steps_text)) {
        return k_exit_usage;
      }
      u32 steps = 0;
      if (!parse_f32(value, options.fly_from) || !parse_f32(to_text, options.fly_to) ||
          !parse_u32(steps_text, steps) || steps < 2) {
        std::fprintf(stderr,
                     "engine-view: --fly expects two positive distances in mesh radii and a step "
                     "count of at least 2\n");
        return k_exit_usage;
      }
      options.fly_frames = steps;
    } else if (a == "--raster") {
      if (!next_value(argc, argv, i, a, value)) return k_exit_usage;
      if (!renderer::parse_raster_mode(value, options.settings.raster)) {
        std::fprintf(stderr, "engine-view: --raster expects direct, hw, vertex, sw, auto, or rt\n");
        return k_exit_usage;
      }
    } else if (a == "--shadows") {
      if (!next_value(argc, argv, i, a, value)) return k_exit_usage;
      // `auto` is the default, not a spelling the flag takes: it is what no flag means.
      if (value == "auto" || !renderer::parse_shadow_mode(value, options.settings.shadows)) {
        std::fprintf(stderr, "engine-view: --shadows expects off, rt, csm, or hybrid\n");
        return k_exit_usage;
      }
    } else if (a == "--shadow-ray-distance" || a == "--shadow-ray-band") {
      if (!next_value(argc, argv, i, a, value)) return k_exit_usage;
      f32 metres = 0.0f;
      if (!parse_f32(value, metres) || !(metres >= 0.0f)) {
        std::fprintf(stderr, "engine-view: %s expects metres, 0 or more\n", std::string(a).c_str());
        return k_exit_usage;
      }
      (a == "--shadow-ray-distance" ? options.settings.shadow_ray_distance_m
                                    : options.settings.shadow_ray_band_m) = metres;
    } else if (a == "--shadow-cascades" || a == "--shadow-map") {
      if (!next_value(argc, argv, i, a, value)) return k_exit_usage;
      u32 n = 0;
      const bool cascades = a == "--shadow-cascades";
      if (!parse_u32(value, n) || (cascades && (n < 1 || n > 4)) ||
          (!cascades && (n < 64 || n > renderer::k_max_shadow_map))) {
        std::fprintf(stderr, cascades ? "engine-view: --shadow-cascades expects 1 to 4\n"
                                      : "engine-view: --shadow-map expects 64 to 4096 texels\n");
        return k_exit_usage;
      }
      (cascades ? options.settings.shadow_cascades : options.settings.shadow_map) = n;
    } else if (a == "--shadow-distance") {
      if (!next_value(argc, argv, i, a, value)) return k_exit_usage;
      if (!parse_f32(value, options.settings.shadow_distance)) {
        std::fprintf(stderr, "engine-view: --shadow-distance expects a positive distance\n");
        return k_exit_usage;
      }
    } else if (a == "--view") {
      if (!next_value(argc, argv, i, a, value)) return k_exit_usage;
      if (!renderer::parse_view_mode(value, options.settings.view_mode)) {
        std::fprintf(stderr,
                     "engine-view: --view expects id, tri, depth, shaded, normals, uv, shadow, "
                     "albedo, occlusion, detail, ramp, sun-specular, or sun-specular-legacy\n");
        return k_exit_usage;
      }
    } else if (a == "--capture") {
      if (!next_value(argc, argv, i, a, options.capture)) return k_exit_usage;
    } else if (a == "--log") {
      if (!next_value(argc, argv, i, a, options.log_spec)) return k_exit_usage;
    } else if (a == "--shaders") {
      if (!next_value(argc, argv, i, a, options.shaders)) return k_exit_usage;
    } else if (a == "--mesh") {
      if (!next_value(argc, argv, i, a, options.mesh)) return k_exit_usage;
    } else if (a == "--procedural") {
      if (!next_value(argc, argv, i, a, options.procedural)) return k_exit_usage;
      options.procedural_given = true;
    } else if (a == "--uv-seams" || a == "--normal-seams") {
      std::string rule;
      if (!next_value(argc, argv, i, a, rule)) return k_exit_usage;
      geometry::SeamRule seam = geometry::SeamRule::protect;
      if (rule == "none") {
        seam = geometry::SeamRule::none;
      } else if (rule == "lock") {
        seam = geometry::SeamRule::lock;
      } else if (rule != "protect") {
        std::fprintf(stderr, "engine-view: a seam rule is none, protect, or lock\n");
        return k_exit_usage;
      }
      (a == "--uv-seams" ? options.lod.uv_seams : options.lod.normal_seams) = seam;
    } else if (a == "--uv-weight" || a == "--normal-weight") {
      std::string thousandths;
      if (!next_value(argc, argv, i, a, thousandths)) return k_exit_usage;
      f32 weight = 0.0f;
      if (!parse_f32_zero_ok(thousandths, weight)) {
        std::fprintf(stderr, "engine-view: %.*s takes a weight in thousandths\n",
                     static_cast<int>(a.size()), a.data());
        return k_exit_usage;
      }
      (a == "--uv-weight" ? options.lod.uv_weight : options.lod.normal_weight) = weight / 1000.0f;
    } else if (a == "--scene") {
      if (!next_value(argc, argv, i, a, options.scene)) return k_exit_usage;
    } else if (a == "--ddc") {
      if (!next_value(argc, argv, i, a, options.ddc)) return k_exit_usage;
    } else if (a == "--materials") {
      if (!next_value(argc, argv, i, a, options.materials)) return k_exit_usage;
    } else if (a == "--no-cache") {
      options.cache = false;
    } else if (a == "--no-present-timing") {
      options.present_timing = false;
    } else if (a == "--borderless") {
      options.borderless = true;
    } else if (a == "--fullscreen") {
      options.fullscreen = true;
    } else if (a == "--no-vsync") {
      options.vsync = false;
    } else if (a == "--no-cull") {
      options.settings.cull = false;
    } else if (a == "--no-occlusion") {
      options.settings.occlusion = false;
    } else if (a == "--no-cone") {
      options.settings.cone = false;
    } else if (a == "--no-shadow-casters") {
      options.settings.shadow_casters = false;
    } else if (a == "--no-medium") {  // brief-volumetrics
      options.no_medium = true;
    } else if (a == "--medium-debug") {  // brief-volumetrics
      if (!next_value(argc, argv, i, a, value)) return k_exit_usage;
      options.medium_debug = value;
    } else if (a == "--collision-draw") {  // P62
      options.collision_draw = true;
    } else if (a == "--collision-draw-radius") {  // P62
      if (!next_value(argc, argv, i, a, value)) return k_exit_usage;
      options.collision_draw = true;
      options.collision_draw_radius = std::strtof(value.c_str(), nullptr);
      if (!(options.collision_draw_radius > 0.0f)) {
        std::fprintf(stderr, "--collision-draw-radius expects metres above 0\n");
        return k_exit_usage;
      }
    } else if (a == "--no-texture-sharing") {
      options.settings.share_textures = false;
    } else if (a == "--no-lights" || a == "--no-stand-in-lights" || a == "--no-scene-lights") {
      // One branch for the three (R256), since MSVC caps this chain's depth: `--no-lights` is both
      // halves, the stand-in's two and the scene's fires' lights and lamps (R239).
      if (a != "--no-scene-lights") options.settings.lights = false;
      if (a != "--no-stand-in-lights") options.settings.scene_lights = false;
    } else if (a == "--terrain-async") {
      options.terrain_async = true;
    } else if (a == "--orbit-lights") {
      options.settings.orbit_lights = true;
    } else if (a == "--sun") {
      std::string v;
      if (!next_value(argc, argv, i, a, v)) return k_exit_usage;
      const usize comma = v.find(',');
      char* end = nullptr;
      const f64 az = std::strtod(v.c_str(), &end);
      const bool az_ok = comma != std::string::npos && end == v.c_str() + comma;
      const f64 el = az_ok ? std::strtod(v.c_str() + comma + 1, &end) : 0.0;
      if (!az_ok || *end != '\0' || !std::isfinite(az) || !(el >= -90.0 && el <= 90.0)) {
        std::fprintf(stderr,
                     "engine-view: --sun takes <azimuth,elevation> in degrees, the elevation "
                     "within -90..90\n");
        return k_exit_usage;
      }
      options.settings.sun_azimuth_deg = static_cast<f32>(az);
      options.settings.sun_elevation_deg = static_cast<f32>(el);
    } else if (a == "--sun-rate") {
      if (!next_value(argc, argv, i, a, value)) return k_exit_usage;
      char* end = nullptr;
      const double v = std::strtod(value.c_str(), &end);
      if (end == value.c_str() || *end != '\0' || !(v >= 0.0) || v > 1.0e7) {
        std::fprintf(stderr,
                     "engine-view: --sun-rate expects game seconds per real second, 0 to 1e7\n");
        return k_exit_usage;
      }
      options.sun_rate = v;
    } else if (a == "--day-length") {
      // The day's length in real seconds (renderer/clocks.h): the sun rate said the other way
      // round, 3,600 a sixty-minute day, 0 a still sky.
      if (!next_value(argc, argv, i, a, value)) return k_exit_usage;
      char* end = nullptr;
      const double v = std::strtod(value.c_str(), &end);
      if (end == value.c_str() || *end != '\0' || !(v >= 0.0) || !std::isfinite(v) ||
          (v > 0.0 && v < 86'400.0 / 1.0e7)) {
        std::fprintf(stderr,
                     "engine-view: --day-length expects real seconds a day (3600 is a sixty-minute "
                     "day, 0 a still sky), at least 0.00864\n");
        return k_exit_usage;
      }
      options.sun_rate = renderer::sun_rate_of_day(v);
    } else if (a == "--world-rate") {
      // World seconds a real second: what every animation and the dunes' time-lapse run at.
      if (!next_value(argc, argv, i, a, value)) return k_exit_usage;
      char* end = nullptr;
      const double v = std::strtod(value.c_str(), &end);
      if (end == value.c_str() || *end != '\0' || !(v >= 0.0) || v > 1.0e7) {
        std::fprintf(stderr,
                     "engine-view: --world-rate expects world seconds per real second, 0 to 1e7 "
                     "(0 pauses every animation, 1 is real time)\n");
        return k_exit_usage;
      }
      options.world_rate = v;
    } else if (a == "--sky-disc-scale") {
      if (!next_value(argc, argv, i, a, value)) return k_exit_usage;
      char* end = nullptr;
      const double v = std::strtod(value.c_str(), &end);
      if (end == value.c_str() || *end != '\0' || !(v >= 1.0 && v <= 20.0)) {
        std::fprintf(stderr,
                     "engine-view: --sky-disc-scale expects a factor on the sun's and the moon's "
                     "discs, 1 (physical) to 20\n");
        return k_exit_usage;
      }
      options.sky_disc_scale = static_cast<f32>(v);
    } else if (a == "--time-of-day") {
      if (!next_value(argc, argv, i, a, value)) return k_exit_usage;
      char* end = nullptr;
      const double v = std::strtod(value.c_str(), &end);
      if (end == value.c_str() || *end != '\0' || !(v >= 0.0 && v < 24.0)) {
        std::fprintf(stderr,
                     "engine-view: --time-of-day expects an hour, 0 to 24 (17.5 is 17:30)\n");
        return k_exit_usage;
      }
      options.time_of_day = v;
    } else if (a == "--ground-time") {
      if (!next_value(argc, argv, i, a, value)) return k_exit_usage;
      char* end = nullptr;
      const double v = std::strtod(value.c_str(), &end);
      if (end == value.c_str() || *end != '\0' || !std::isfinite(v)) {
        std::fprintf(stderr,
                     "engine-view: --ground-time expects game seconds (94608000 is three years)\n");
        return k_exit_usage;
      }
      options.ground_time_s = v;
    } else if (a == "--exposure" || a == "--exposure-ev100") {
      if (!next_value(argc, argv, i, a, value)) return k_exit_usage;
      char* end = nullptr;
      const double v = std::strtod(value.c_str(), &end);
      if (end == value.c_str() || *end != '\0' || !(v >= -30.0 && v <= 30.0)) {
        std::fprintf(stderr, "engine-view: %s expects stops, -30 to 30\n", std::string(a).c_str());
        return k_exit_usage;
      }
      if (a == "--exposure") {
        options.settings.exposure_ev = static_cast<f32>(v);
      } else {
        options.settings.exposure_ev100 = static_cast<f32>(v);
      }
    } else if (a == "--validation") {
      options.validation = true;
    } else if (a == "--camera-path") {
      if (!next_value(argc, argv, i, a, options.camera_path)) return k_exit_usage;
    } else if (a == "--overlay") {
      if (!next_value(argc, argv, i, a, options.overlay)) return k_exit_usage;
    } else if (a == "--offscreen") {
      options.offscreen = true;
    } else if (a == "--benchmark") {
      // Offscreen for a flythrough and a replay; a live session measures its window. Resolved
      // after the loop, once `--interactive` may have been seen.
      if (!next_value(argc, argv, i, a, options.benchmark)) return k_exit_usage;
    } else if (a == "--marker-captures") {
      if (!next_value(argc, argv, i, a, options.marker_captures)) return k_exit_usage;
    } else if (a == "--temporal") {
      if (!next_value(argc, argv, i, a, options.temporal)) return k_exit_usage;
    } else if (a == "--capture-channels") {
      if (!next_value(argc, argv, i, a, value)) return k_exit_usage;
      if (!parse_capture_channels(value, options.capture_channels)) {
        std::fprintf(stderr,
                     "engine-view: --capture-channels expects a list of color, light, ids, depth, "
                     "normals and motion, e.g. ids,normals\n");
        return k_exit_usage;
      }
      options.capture_channels_set = true;
    } else if (a == "--interactive") {
      options.interactive = true;
    } else if (a == "--walk") {
      options.walk = true;
    } else if (a == "--start") {
      std::string position;
      std::string angles;
      if (!next_value(argc, argv, i, a, position) || !next_value(argc, argv, i, a, angles)) {
        return k_exit_usage;
      }
      f64 p[3] = {};
      f64 yp[2] = {};
      if (!parse_numbers(position, p, 3, 1.0e300) || !parse_numbers(angles, yp, 2, 720.0) ||
          !(yp[1] > -90.0 && yp[1] < 90.0)) {
        std::fprintf(stderr,
                     "engine-view: --start expects a position and two angles in degrees, e.g. "
                     "--start 0,4,900 0,-5 (x,y,z yaw,pitch; pitch within -90..90)\n");
        return k_exit_usage;
      }
      // Anywhere a world cell can name (world.h): a world position is i32 cells of 64 m, 1.37e11 m
      // each way, and one past that has no cell for the renderer to put the eye in.
      const WorldPos at{p[0], p[1], p[2]};
      if (!world_cell_valid(at)) {
        std::fprintf(stderr,
                     "engine-view: --start %s is outside the world: a position's every coordinate "
                     "must be within %.0f m of the origin, where a 64 m cell's i32 index ends\n",
                     position.c_str(), k_world_extent_m);
        return k_exit_usage;
      }
      options.start_given = true;
      options.start_position = at;
      options.start_yaw_deg = static_cast<f32>(yp[0]);
      options.start_pitch_deg = static_cast<f32>(yp[1]);
    } else if (a == "--record-input") {
      if (!next_value(argc, argv, i, a, options.record_input)) return k_exit_usage;
    } else if (a == "--report") {
      if (!next_value(argc, argv, i, a, g_report.path)) return k_exit_usage;
      g_report.frames.enable();
      g_report.long_frames.enable();  // T212: the report's long frames by cause
    } else if (a == "--startup-trace") {
      if (!next_value(argc, argv, i, a, options.startup_trace)) return k_exit_usage;
    } else if (a == "--memory-report") {
      view::memory_report().enable();               // before the load, so its blocks are logged
    } else if (a == "--memory-report-floor-mib") {  // the report, its logs down to n MiB (apps.md)
      u32 n = 0;
      if (!next_value(argc, argv, i, a, value) || !parse_u32(value, n) || n == 0)
        return k_exit_usage;
      view::memory_report().enable(u64{n} << 20);
    } else if (a == "--no-loading-overlay") {
      options.loading_overlay = false;
    } else if (a == "--load-on-main") {
      options.load_on_main = true;
    } else if (a == "--test-slow-load") {
      std::string text;
      if (!next_value(argc, argv, i, a, text) || !parse_u32(text, options.test_slow_load_ms) ||
          options.test_slow_load_ms > 60000) {
        std::fprintf(stderr, "engine-view: --test-slow-load takes milliseconds, 0..60000\n");
        return k_exit_usage;
      }
    } else if (a == "--game") {
      if (!next_value(argc, argv, i, a, options.game)) return k_exit_usage;
      options.interactive = true;  // a game is played from the session, live or replayed
    } else if (a == "--player") {  // P52: the player's body (player.h)
      if (!next_value(argc, argv, i, a, options.player)) return k_exit_usage;
    } else if (a == "--game-state" || a == "--audio" || a == "--audio-out") {
      // One branch for the three: this chain is at MSVC's limit of nested blocks (C1061).
      std::string& named = a == "--game-state" ? options.game_state
                           : a == "--audio"    ? options.audio
                                               : options.audio_out;
      if (!next_value(argc, argv, i, a, named)) return k_exit_usage;
    } else if (a == "--on-end") {  // brief P44: the run's end, seen
      if (!next_value(argc, argv, i, a, options.on_end)) return k_exit_usage;
      if (options.on_end != "panel" && options.on_end != "quit") {
        std::fprintf(stderr, "engine-view: --on-end takes panel or quit, not %s\n",
                     options.on_end.c_str());
        return k_exit_usage;
      }
    } else if (a == "--replay-input") {
      if (!next_value(argc, argv, i, a, options.replay_input)) return k_exit_usage;
      options.interactive = true;
    } else if (a == "--inject-input") {
      if (!next_value(argc, argv, i, a, options.inject_input)) return k_exit_usage;
    } else if (a == "--input-map") {
      if (!next_value(argc, argv, i, a, options.input_map)) return k_exit_usage;
    } else if (a == "--tunables") {
      if (!next_value(argc, argv, i, a, options.tunables_file)) return k_exit_usage;
    } else if (a == "--tunable") {
      // Repeated flags accumulate, in order, into one comma list, so a later value for the same
      // name wins exactly as it does within one list; replacing the list dropped every earlier
      // flag's settings without a word.
      std::string spec;
      if (!next_value(argc, argv, i, a, spec)) return k_exit_usage;
      if (!options.tunable_overrides.empty()) options.tunable_overrides.push_back(',');
      options.tunable_overrides += spec;
    } else if (a == "--census") {
      options.census = true;
    } else if (a == "--census-pixels") {
      options.census = true;
      options.census_pixels = true;
    } else if (a == "--verify-occlusion") {
      options.verify_occlusion = true;
    } else if (a == "--world") {
      options.world = true;
    } else if (a == "--world-instances") {
      std::string how;
      if (!next_value(argc, argv, i, a, how)) return k_exit_usage;
      if (how != "tiles" && how != "whole") {
        std::fprintf(stderr, "engine-view: --world-instances takes tiles or whole, not %s\n",
                     how.c_str());
        return k_exit_usage;
      }
      options.world_instances = how == "tiles";
    } else if (a == "--far-forest") {
      std::string how;
      if (!next_value(argc, argv, i, a, how)) return k_exit_usage;
      if (how != "on" && how != "off") {
        std::fprintf(stderr, "engine-view: --far-forest takes on or off, not %s\n", how.c_str());
        return k_exit_usage;
      }
      options.settings.far_forest = how == "on";
    } else if (a == "--world-log") {
      if (!next_value(argc, argv, i, a, options.world_log)) return k_exit_usage;
    } else if (a == "--world-handover") {
      if (!next_value(argc, argv, i, a, options.world_handover)) return k_exit_usage;
    } else if (a == "--require-quiet") {
      options.require_quiet = true;
    } else if (a == "--repeat" || a == "--warmup" || a == "--wait-quiet") {
      if (!next_value(argc, argv, i, a, value)) return k_exit_usage;
      u32 n = 0;
      if (!parse_u32(value, n) || (a == "--repeat" && (n == 0 || n > 100))) {
        std::fprintf(stderr, "engine-view: %.*s expects a number%s\n", static_cast<int>(a.size()),
                     a.data(), a == "--repeat" ? " within 1..100" : "");
        return k_exit_usage;
      }
      if (a == "--repeat") options.repeats = n;
      if (a == "--warmup") options.warmup = n;
      if (a == "--wait-quiet") options.wait_quiet_s = n;
    } else if (a == "--swapchain-images" || a == "--frames-in-flight") {
      if (!next_value(argc, argv, i, a, value)) return k_exit_usage;
      u32 n = 0;
      const bool images = a == "--swapchain-images";
      if (!parse_u32(value, n) || n < (images ? 2u : 1u) || n > (images ? 8u : 3u)) {
        std::fprintf(stderr, "engine-view: %.*s expects a number within %s\n",
                     static_cast<int>(a.size()), a.data(), images ? "2..8" : "1..3");
        return k_exit_usage;
      }
      (images ? options.swapchain_images : options.frames_in_flight) = n;
    } else if (a == "--present-max-hz") {
      if (!next_value(argc, argv, i, a, value)) return k_exit_usage;
      u32 n = 0;
      if (!parse_u32(value, n) || n > 100000u) {
        std::fprintf(stderr, "engine-view: --present-max-hz expects a number within 0..100000\n");
        return k_exit_usage;
      }
      options.present_max_hz = static_cast<i64>(n);
    } else if (a == "--present") {
      if (!next_value(argc, argv, i, a, options.present)) return k_exit_usage;
      if (!view::parse_present_mode(options.present, nullptr)) {
        std::fprintf(stderr,
                     "engine-view: --present expects fifo, fifo-relaxed, mailbox, immediate or "
                     "fifo-latest-ready\n");
        return k_exit_usage;
      }
    } else if (a == "--pace") {
      if (!next_value(argc, argv, i, a, options.pace)) return k_exit_usage;
      if (options.pace != "auto" && options.pace != "off" && options.pace != "display") {
        std::fprintf(stderr, "engine-view: --pace expects auto, display or off\n");
        return k_exit_usage;
      }
    } else if (a == "--windowed") {
      options.windowed = true;
    } else if (a == "--present-bits") {
      if (!next_value(argc, argv, i, a, value)) return k_exit_usage;
      if (value == "auto") {
        options.present_bits = 0;
      } else if (value == "8" || value == "10") {
        options.present_bits = value == "8" ? 8u : 10u;
      } else {
        std::fprintf(stderr, "engine-view: --present-bits expects auto, 8 or 10\n");
        return k_exit_usage;
      }
    } else if (a == "--present-format") {
      if (!next_value(argc, argv, i, a, value)) return k_exit_usage;
      if (value == "auto") {
        options.present_format = gfx::PresentFormat::Auto;
      } else if (value == "sdr8") {
        options.present_format = gfx::PresentFormat::Sdr8;
      } else if (value == "sdr10") {
        options.present_format = gfx::PresentFormat::Sdr10;
      } else if (value == "hdr10") {
        options.present_format = gfx::PresentFormat::Hdr10;
      } else if (value == "scrgb") {
        options.present_format = gfx::PresentFormat::ScRgb;
      } else if (value == "linear") {
        options.present_format = gfx::PresentFormat::Linear;
      } else {
        std::fprintf(stderr,
                     "engine-view: --present-format expects auto, sdr8, sdr10, hdr10, scrgb or "
                     "linear\n");
        return k_exit_usage;
      }
      options.present_format_set = true;
    } else if (a == "--peak-nits" || a == "--paper-white-nits") {
      if (!next_value(argc, argv, i, a, value)) return k_exit_usage;
      char* end = nullptr;
      const double nits = std::strtod(value.c_str(), &end);
      if (end == value.c_str() || *end != '\0' || !(nits > 0.0) || nits > 10000.0) {
        std::fprintf(stderr, "engine-view: %s expects nits, more than 0 and at most 10000\n",
                     std::string(a).c_str());
        return k_exit_usage;
      }
      (a == "--peak-nits" ? options.settings.peak_nits : options.settings.paper_white_nits) =
          static_cast<f32>(nits);
    } else if (a == "--dither") {
      if (!next_value(argc, argv, i, a, value)) return k_exit_usage;
      if (value != "on" && value != "off") {
        std::fprintf(stderr, "engine-view: --dither expects on or off\n");
        return k_exit_usage;
      }
      options.settings.dither = value == "on";
    } else if (a == "--dump-action-map") {
      if (!next_value(argc, argv, i, a, options.dump_action_map)) return k_exit_usage;
    } else if (a == "--water-quality") {
      if (!next_value(argc, argv, i, a, value)) return k_exit_usage;
      if (!renderer::parse_water_quality(value, options.settings.water_quality)) {
        std::fprintf(stderr, "engine-view: --water-quality expects low or high\n");
        return k_exit_usage;
      }
    } else {
      std::fprintf(stderr, "engine-view: unknown argument %.*s\n%s", static_cast<int>(a.size()),
                   a.data(), k_usage);
      return k_exit_usage;
    }
  }
  if (!options.dump_action_map.empty()) return dump_action_map(options);
  if (options.width == 0 || options.height == 0 || options.grid < 2 || options.grid > 2048) {
    std::fprintf(stderr, "engine-view: size must be positive and --grid within 2..2048\n");
    return k_exit_usage;
  }
  if (options.grid_instances > 64) {
    std::fprintf(stderr, "engine-view: --grid-instances must be at most 64\n");
    return k_exit_usage;
  }
  if (!options.procedural.empty() && options.procedural != "heightfield" &&
      options.procedural != "shredded-atlas") {
    std::fprintf(stderr, "engine-view: --procedural must be heightfield or shredded-atlas\n");
    return k_exit_usage;
  }
  if (options.settings.side_yaw > radians(80.0f)) {
    std::fprintf(stderr, "engine-view: --side-yaw must be under 80 degrees\n");
    return k_exit_usage;
  }
  if (options.settings.peripheral_lod < 1.0f) {
    std::fprintf(stderr, "engine-view: --peripheral-lod must be at least 1\n");
    return k_exit_usage;
  }
  if (!options.scene.empty() && (!options.mesh.empty() || options.grid_instances != 0)) {
    std::fprintf(stderr, "engine-view: --scene names its own meshes and instances\n");
    return k_exit_usage;
  }
  if (options.ground_time_s.has_value() && options.scene.empty()) {
    std::fprintf(stderr, "engine-view: --ground-time is a scene file's terrain's; name --scene\n");
    return k_exit_usage;
  }
  if (options.animate && options.mesh.empty() && options.scene.empty()) {
    std::fprintf(stderr,
                 "engine-view: --animate needs a skinned mesh: --mesh <file.gltf|file.glb> or a "
                 "--scene file naming one. The procedural heightfield has no skin.\n");
    return k_exit_usage;
  }
#if !ENGINE_VIEW_ANIMATION
  if (options.morph_animate) {
    // The clips come through the capability's library, so the pose stage has no curve to play in
    // this build; `--morph` (the static stage) is the renderer's and still works.
    std::fprintf(stderr,
                 "engine-view: --morph-animate needs the animation capability, which this build "
                 "does not have. Configure with ENGINE_WITH_ANIMATION=ON and ENGINE_WITH_ECS=ON "
                 "(the minimal presets switch both off); --morph works without it.\n");
    return k_exit_usage;
  }
  if (options.animate) {
    // The capability is not in this build (ENGINE_WITH_ANIMATION=OFF, ENGINE_WITH_ECS=OFF, or a
    // minimal preset). Say which switch, rather than drawing a character standing still.
    std::fprintf(stderr,
                 "engine-view: --animate needs the animation capability, which this build does "
                 "not have. Configure with ENGINE_WITH_ANIMATION=ON and ENGINE_WITH_ECS=ON (the "
                 "minimal presets switch both off).\n");
    return k_exit_usage;
  }
#endif
  if (options.reference != 0 && (options.bounces > 64 || options.spp_batch == 0)) {
    std::fprintf(stderr, "engine-view: --bounces must be at most 64 and --spp-batch at least 1\n");
    return k_exit_usage;
  }
  // A reference of an animated scene is a reference of **one posed frame**, which needs no special
  // path: the frame the reference renders first writes the deformed-vertex pool and builds the
  // acceleration structures from it, and the reference traces those. What it cannot do is play a
  // clip, because it renders one frame — so `--frames` means nothing here and the pose is the one
  // the windowed path's *first* frame would draw. Say so rather than let a caller believe a
  // number that does nothing.
  if (options.reference != 0 && options.animate && options.frames > 1) {
    std::fprintf(stderr,
                 "engine-view: --reference renders one frame, so --frames is ignored and the pose "
                 "is the one after a single tick.\n");
  }
  // ---- the interactive camera's flags ----------------------------------------------------------
  // A live session is somebody at a window; a replay is a file. Everything below follows from
  // which one this is, which is why `--benchmark` and `--marker-captures` are resolved here.
  view::install_crash_records(&g_report, options.benchmark);  // T216 (session_records.h)
  const bool live = options.interactive && options.replay_input.empty();
  if (options.interactive &&
      (options.animate || options.morph_animate || options.reference != 0 ||
       options.fly_frames > 0 || options.census || options.verify_occlusion)) {
    std::fprintf(stderr,
                 "engine-view: --interactive and --replay-input fly the camera themselves, a fixed "
                 "tick at a time; --animate, --morph-animate, --reference, --fly, --census and "
                 "--verify-occlusion run frame loops of their own\n");
    return k_exit_usage;
  }
  if (live && options.offscreen) {
    std::fprintf(stderr,
                 "engine-view: --interactive needs a window, since nobody can fly one that is not "
                 "there; replay a recording offscreen with --replay-input <log> --offscreen\n");
    return k_exit_usage;
  }
  if (live && !options.marker_captures.empty()) {
    std::fprintf(stderr,
                 "engine-view: a live session draws into its window and has no offscreen target "
                 "to capture a marker from; record it with --record-input, then replay it with "
                 "--replay-input <log> --marker-captures <dir>\n");
    return k_exit_usage;
  }
  if (!options.record_input.empty() && !live) {
    std::fprintf(stderr,
                 "engine-view: --record-input records a live --interactive session; a replay is "
                 "already a recording\n");
    return k_exit_usage;
  }
  if (!options.inject_input.empty() && !live) {
    std::fprintf(stderr,
                 "engine-view: --inject-input feeds the window of a live --interactive "
                 "session\n");
    return k_exit_usage;
  }
  if (!options.replay_input.empty() && !options.camera_path.empty()) {
    std::fprintf(stderr,
                 "engine-view: a replay starts where its recording started; --camera-path would "
                 "start it somewhere else\n");
    return k_exit_usage;
  }
  if (options.start_given && !live) {
    std::fprintf(stderr,
                 "engine-view: --start is where a live --interactive session begins; a replay "
                 "starts where its recording started\n");
    return k_exit_usage;
  }
  if (options.start_given && !options.camera_path.empty()) {
    std::fprintf(stderr,
                 "engine-view: --start and --camera-path both say where the session begins; "
                 "give one\n");
    return k_exit_usage;
  }
  if (!options.game_state.empty() && options.game.empty()) {
    std::fprintf(stderr, "engine-view: --game-state is a --game module's state; name the module\n");
    return k_exit_usage;
  }
  if (!options.audio_out.empty() && options.audio != "null") {
    std::fprintf(stderr,
                 "engine-view: --audio-out keeps the null backend's render; pass --audio null\n");
    return k_exit_usage;
  }
#if !ENGINE_VIEW_GAME
  if (!options.game.empty()) {
    return unavailable(
        "--game runs a game module through the module host, and this build has "
        "none (ENGINE_WITH_HOTLOAD is off, as in the minimal build)",
        "");
  }
#endif
#if !(ENGINE_VIEW_ANIMATION && ENGINE_VIEW_GAME)
  if (!options.player.empty()) {
    return unavailable(
        "--player stands a skinned body through the animation capability and the actors, and "
        "this build has neither both (ENGINE_WITH_ANIMATION and ENGINE_WITH_HOTLOAD)",
        "");
  }
#endif
  if (!options.player.empty() && (!options.interactive || options.reference != 0)) {
    std::fprintf(stderr,
                 "engine-view: --player stands a body on the walking session's walker: add "
                 "--interactive, --replay-input, --inject-input or --game\n");
    return k_exit_usage;
  }
  if (options.walk && !live) {
    std::fprintf(stderr,
                 "engine-view: --walk starts a live --interactive session walking; a replay "
                 "starts as its recording started\n");
    return k_exit_usage;
  }
  if (!options.interactive && !options.input_map.empty()) {
    std::fprintf(stderr,
                 "engine-view: --input-map is the interactive camera's bindings; add "
                 "--interactive or --replay-input\n");
    return k_exit_usage;
  }
  // `--windowed` keeps a replay's `--benchmark` in the window: a presentation change is measured
  // on the recorded input at the recorded pace, which is the only fair before and after of one
  // (docs/subsystems/apps.md, "Pacing"). A marker capture and `--offscreen` are offscreen things.
  // It also flies a camera path there at the path's own speed in real time, which is how the
  // ground's tiles are measured keeping up with a player's clock rather than waiting for each frame
  // (docs/experiments/world-tiles-window-2026-10-03.md).
  if (options.windowed && ((options.replay_input.empty() && options.camera_path.empty()) ||
                           options.offscreen || !options.marker_captures.empty() || live)) {
    std::fprintf(stderr,
                 "engine-view: --windowed flies a --replay-input or a --camera-path in the window; "
                 "it cannot be --offscreen, --interactive or take --marker-captures\n");
    return k_exit_usage;
  }
  if (!live && !options.windowed &&
      (!options.benchmark.empty() || !options.marker_captures.empty() ||
       options.verify_occlusion)) {
    options.offscreen = true;
  }
  // `--temporal` (R171 leg 4) is measured in the plain offscreen loop, the one that draws every
  // frame of the path in order.
  if (!options.temporal.empty() && (live || !options.offscreen || !options.benchmark.empty() ||
                                    !options.marker_captures.empty() || options.verify_occlusion ||
                                    options.capture_every != 0)) {
    std::fprintf(stderr,
                 "engine-view: --temporal measures a plain --offscreen run (no --benchmark, "
                 "--marker-captures, --verify-occlusion, --capture-every or replay)\n");
    return k_exit_usage;
  }
  // An interactive window steps the dunes' rate with `,` and `.` (TerrainMotion::set_rate), so a
  // dune terrain is drawn as terrain levels even at --time-rate 0: the motion has to exist to be
  // set going (RenderSettings::time_rate_live). Offscreen the keys do nothing and the rate is the
  // flag's.
  if (options.interactive && !options.offscreen) options.settings.time_rate_live = true;
  // `--present-bits` and `--present-format` name one choice (E39): one or the other, or both
  // agreeing; `auto`, `sdr8` and `sdr10` are the bits' `auto`, 8 and 10.
  {
    const gfx::PresentFormat from_bits = options.present_bits == 8    ? gfx::PresentFormat::Sdr8
                                         : options.present_bits == 10 ? gfx::PresentFormat::Sdr10
                                                                      : gfx::PresentFormat::Auto;
    if (options.present_format_set) {
      if (options.present_bits != 0 && from_bits != options.present_format) {
        std::fprintf(stderr,
                     "engine-view: --present-bits %u and --present-format %s ask for different "
                     "formats; give one\n",
                     options.present_bits, gfx::present_format_name(options.present_format));
        return k_exit_usage;
      }
      options.present_bits = options.present_format == gfx::PresentFormat::Sdr8    ? 8u
                             : options.present_format == gfx::PresentFormat::Sdr10 ? 10u
                                                                                   : 0u;
    } else {
      options.present_format = from_bits;
    }
  }
  const bool hdr_output = options.present_format == gfx::PresentFormat::Hdr10 ||
                          options.present_format == gfx::PresentFormat::ScRgb;
  // The exposed radiance before any curve (gfx::DisplayEncoding::Linear) is a picture for an EXR,
  // not for a display: nothing presents it.
  const bool linear_output = options.present_format == gfx::PresentFormat::Linear;
  if (linear_output && !options.offscreen) {
    std::fprintf(stderr,
                 "engine-view: --present-format linear is the radiance before any curve, which no "
                 "display takes; draw it --offscreen and --capture it as an .exr\n");
    return k_exit_usage;
  }
  if ((hdr_output || linear_output) && options.reference != 0) {
    std::fprintf(stderr,
                 "engine-view: --reference writes the path tracer's 8-bit picture; an HDR "
                 "--present-format has no reference yet\n");
    return k_exit_usage;
  }
  // An offscreen run's target is the renderer's own 8-bit one, whatever `--present-bits` says: its
  // capture is an 8-bit PNG, and a picture quantized once at 8 bits with the dither is a better
  // 8-bit picture than a 10-bit one rounded again (renderer.md, "The output encode").
  if (options.offscreen &&
      (!options.present.empty() || options.pace != "auto" || options.swapchain_images != 3 ||
       options.frames_in_flight != k_frames_in_flight || options.borderless || options.fullscreen ||
       !options.present_timing || options.present_bits != 0)) {
    std::fprintf(stderr,
                 "engine-view: --present, --present-bits, --swapchain-images, --frames-in-flight, "
                 "--pace, --borderless, --fullscreen and --no-present-timing are the window's; an "
                 "offscreen run "
                 "has none (its target is 8 bits, as its PNG is)\n");
    return k_exit_usage;
  }
  // Offscreen, an HDR --present-format draws into the HDR format with the HDR encode (E39): what
  // the encode's cost is measured on and an EXR captures. Its picture is PQ codes, scRGB's linear
  // light or the radiance's half floats, which an 8-bit PNG cannot hold, so it is captured as its
  // light in a half-float EXR (renderer/capture.h, `capture_light`; roadmap R79) and never as a
  // PNG. Which file a capture is follows from that and from the name `--capture` gives: an .exr is
  // the light, anything else the PNG it always was; `--capture-channels` adds the other one.
  const bool light_picture = hdr_output || linear_output;
  const bool named_exr = ends_with_exr(options.capture);
  options.capture_exr = light_picture || named_exr;
  renderer::CaptureChannels& channels = options.capture_channels;
  {
    const bool color_listed = options.capture_channels_set && channels.color;
    if (light_picture && (color_listed || (!options.capture.empty() && !named_exr))) {
      std::fprintf(stderr,
                   "engine-view: a --present-format %s picture is captured as its light, a "
                   "half-float .exr; it has no 8-bit color channel or PNG\n",
                   gfx::present_format_name(options.present_format));
      return k_exit_usage;
    }
    if (options.capture_exr) {
      channels.color = color_listed;
      channels.light = true;
    } else {
      channels.color = true;
    }
    if (options.capture_channels_set && options.capture.empty() &&
        options.marker_captures.empty()) {
      std::fprintf(stderr,
                   "engine-view: --capture-channels says what --capture and --marker-captures "
                   "write; give one of them\n");
      return k_exit_usage;
    }
  }
  if (channels.ids || channels.depth || channels.normals) {
    // The id buffer, depth and normals come out of the renderer's own target; a window's capture
    // is a read of the presented swapchain image, which is the picture and nothing else.
    if (!options.offscreen || options.reference != 0) {
      std::fprintf(stderr,
                   "engine-view: --capture-channels reads the renderer's own target, so it needs "
                   "an offscreen run (--offscreen, --marker-captures, or --replay-input with "
                   "either); --reference writes a picture only\n");
      return k_exit_usage;
    }
    if (options.capture.empty() && options.marker_captures.empty()) {
      std::fprintf(stderr,
                   "engine-view: --capture-channels says what --capture and --marker-captures "
                   "write; give one of them\n");
      return k_exit_usage;
    }
  }
  if (!options.benchmark.empty() && options.camera_path.empty() && !options.interactive) {
    std::fprintf(stderr,
                 "engine-view: --benchmark flies a camera path; name one with --camera-path (a "
                 "still camera is render.benchmark's)\n");
    return k_exit_usage;
  }
  if (options.census && options.benchmark.empty()) {
    std::fprintf(stderr, "engine-view: --census reads back a --benchmark run's frames\n");
    return k_exit_usage;
  }
  // ---- a streamed world (world_view.h) ----------------------------------------------------------
  // What the scene file says is only known once it is read, so these are the flags' own
  // conflicts; a file whose `world` block meets one of them is refused when it is read.
  if (options.world || !options.world_log.empty() || !options.world_handover.empty()) {
#if !ENGINE_VIEW_WORLD
    std::fprintf(stderr,
                 "engine-view: --world, --world-log and --world-handover need the world "
                 "capability, and this build has none (ENGINE_WITH_WORLD=OFF or "
                 "ENGINE_MINIMAL=ON)\n");
    return k_exit_usage;
#else
    // The ray path and traced shadows follow a streamed world's tail since 2026-10-12 (renderer.md,
    // "Instances that come and go"); a deformed or animated tail does not, nor do the reference
    // renderer and the occlusion check, which compare against a scene loaded whole.
    if (options.settings.deform || options.reference != 0 || options.verify_occlusion ||
        options.animate || options.morph_animate) {
      std::fprintf(stderr,
                   "engine-view: a streamed world's instances come and go between frames, which "
                   "are drawn rigid: --deform, --animate, --morph-animate, --reference and "
                   "--verify-occlusion are refused with --world\n");
      return k_exit_usage;
    }
    if (!options.world_handover.empty() && (!options.offscreen || options.camera_path.empty())) {
      std::fprintf(stderr,
                   "engine-view: --world-handover flies a --camera-path offscreen, one frame at a "
                   "time; add both\n");
      return k_exit_usage;
    }
#endif
  }
  if (options.reference != 0 && !options.camera_path.empty()) {
    std::fprintf(stderr,
                 "engine-view: --reference renders one frame from the orbit camera; fly a path "
                 "with --offscreen or in the window\n");
    return k_exit_usage;
  }
  // `--animate` runs offscreen since A44 (apps.md, "Animation in a session").
  if (options.offscreen && (options.morph_animate || options.reference != 0)) {
    std::fprintf(stderr, "engine-view: --offscreen draws no --morph-animate or --reference\n");
    return k_exit_usage;
  }
  // An interactive session ends when its log does or its window closes, not after a default count.
  if (!options.capture.empty() && options.frames == 0 && options.camera_path.empty() &&
      !options.interactive) {
    options.frames = 60;
  }
  // A fly-in shorter than the path says nothing about the path, so `--fly` sets the frame count
  // when nothing else did; a caller that gave one keeps it (a longer run repeats the last step,
  // which is how "and then it sat there" is measured).
  if (options.fly_frames > 0 && options.frames == 0) options.frames = options.fly_frames;

  log::StreamSink stderr_sink(stderr, log::StreamSink::Format::Text);
  stderr_sink.set_min_level(log::Level::Warn);
  log::add_sink(&stderr_sink);
  if (!options.log_spec.empty()) {
    // With an explicit spec the category levels decide what reaches stderr.
    stderr_sink.set_min_level(log::Level::Trace);
    log::apply_level_spec("warn");
    log::apply_level_spec(options.log_spec);
  }
  // The startup trace from here on, dated from the process's launch (startup.h): before the
  // tunables and the device, so everything that costs time before the first frame is in it.
  if (!options.startup_trace.empty()) {
    std::string why;
    if (!view::startup_trace().start(options.startup_trace, g_main_ns, &why)) {
      std::fprintf(stderr, "engine-view: --startup-trace: %s\n", why.c_str());
      return k_exit_usage;
    }
  }

  // Tunables before anything reads one: the renderer's, and the interactive camera's, which a
  // live session reads once as it starts.
  if (!options.tunables_file.empty()) {
    Vector<std::string> problems;
    if (!tunables::load_file(options.tunables_file.c_str(), &problems)) {
      for (const std::string& problem : problems)
        std::fprintf(stderr, "engine-view: --tunables: %s\n", problem.c_str());
      log::remove_sink(&stderr_sink);
      return k_exit_usage;
    }
  }
  if (!options.tunable_overrides.empty()) {
    std::string problem;
    if (!tunables::apply_overrides(options.tunable_overrides, &problem)) {
      std::fprintf(stderr, "engine-view: --tunable: %s\n", problem.c_str());
      log::remove_sink(&stderr_sink);
      return k_exit_usage;
    }
  }
  Interactive interactive;
  if (options.interactive) {
    const int prepared = prepare_interactive(options, interactive);
    if (prepared != 0) {
      log::remove_sink(&stderr_sink);
      return prepared;
    }
  }
  // **A recording made with a game module replays only with one** (fly_camera.h, the header's
  // `game` block): the module's calls can move the walker, so without it the replay would walk
  // somewhere else without saying so, and it is refused instead — in every build, before anything
  // is loaded. The module's name is checked below, once it is loaded.
  if (interactive.replay && interactive.header.has_game && options.game.empty()) {
    log::remove_sink(&stderr_sink);
    return fail("replay", options.replay_input + " was recorded with the game module '" +
                              interactive.header.game_module + "' (build " +
                              std::to_string(interactive.header.game_build) +
                              "), whose calls can move the walker; replay it with --game and that "
                              "module, or it would walk somewhere else without saying so");
  }
#if ENGINE_VIEW_ANIMATION && ENGINE_VIEW_GAME
  // **--player: the rig measured before any device** (player.h), so a mesh with no skin is refused
  // at once, by name: its skinned bind pose's height, the scale to the header's walker height times
  // `view.player.scale`, its head and where the eye sits from it, its walk and idle clips.
  std::unique_ptr<view::PlayerBody> player_body;
  struct PlayerScope {
    ~PlayerScope() { g_player = nullptr; }
  } player_scope;
  if (!options.player.empty()) {
    if (options.scene.empty()) {
      log::remove_sink(&stderr_sink);
      return fail("player", "--player stands a body on a scene's ground; name one with --scene");
    }
    const view::WalkParams& walk = interactive.header.walk;
    view::PlayerRig rig;
    std::string why;
    if (!view::measure_player_rig(options.player, walk.height, walk.eye_height, rig, why)) {
      log::remove_sink(&stderr_sink);
      return fail("player", why);
    }
    std::fprintf(stderr,
                 "engine-view: player: %s, %u joints, %.3f m tall (x%.4f of its bind pose), head "
                 "%s (%s), eye %s (%s)\n",
                 rig.mesh.c_str(), rig.joints, static_cast<f64>(rig.target_height_m),
                 static_cast<f64>(rig.scale),
                 rig.head_name.empty() ? "none" : rig.head_name.c_str(), rig.head_from,
                 rig.eye_face ? "at the face" : "the walker's", rig.eye_from);
    player_body = std::make_unique<view::PlayerBody>(std::move(rig));
    g_player = player_body.get();
    const WorldPos start = interactive.header.start.position;
    g_player_start = WorldPos{start.x, start.y - static_cast<f64>(walk.eye_height), start.z};
  }
#endif
#if ENGINE_VIEW_GAME
  // --game: the module loaded before any window or device, so one the host refuses — no entry
  // point, another ABI, an action no map has, a state file of another type — is refused at once.
  view::GameRunner game;
#if ENGINE_VIEW_WORLD_SOUND
  view::GameSoundHost game_sound;  // its hooks are the runner's; declared after it, gone before it
  const struct SoundScope {  // a module-less run that ends with no summary line (game_sound.h)
    ~SoundScope() {
      view::print_solo_summary();
      view::set_session_sound(nullptr, false);
    }
  } sound_scope;
  // **A scene with no module hears its world** (S112-2): the same host, ticked by the session as
  // its observer or by a flight's frames (a sixtieth of a second each), with nothing to play
  // clips. `Off` (the default offscreen) opens nothing and measures no leaves.
  const std::string audio_auto = view::audio_auto_env();  // set under a test or a bench (N1)
  const auto audio_run = [&](bool module, bool ticked, bool has_scene) {
    view::AudioRun run;
    run.windowed = !options.offscreen;
    run.interactive = interactive.on;
    run.module = module;
    run.ends_by_itself = options.frames != 0 || !options.benchmark.empty() ||
                         !options.camera_path.empty() || !options.inject_input.empty() ||
                         interactive.replay;
    run.ticked = ticked;
    run.scene = has_scene;
    run.auto_env = audio_auto;
    return run;
  };
  if (options.game.empty()) {
    std::string sound_error;
    const bool flight = !options.camera_path.empty() && !interactive.on;  // a tick a frame
    const std::string solo_scene = !options.scene.empty() ? options.scene
                                   : interactive.replay   ? std::string(interactive.header.scene)
                                                          : std::string();
    // Ticked by a session (the window's only ticks), or offscreen by a flight's frames.
    const bool ticked = interactive.on || (options.offscreen && flight);
    if (!view::open_solo_sound(
            game_sound, options.audio, audio_run(false, ticked, !solo_scene.empty()),
            options.audio_out, solo_scene,
            flight ? static_cast<u32>(view::k_frame_index_hz) : interactive.header.params.tick_hz,
            &sound_error)) {
      log::remove_sink(&stderr_sink);
      return fail("audio", sound_error);
    }
  }
#endif
  if (!options.game.empty()) {
    view::GameRunner::Config config;
    config.module = options.game;
    config.state_file = options.game_state;
    // The game's content directory (ABI 6's images and fonts): beside the scene file — the command
    // line's, or a replay's header's — and then beside the module.
    config.scene = !options.scene.empty() ? options.scene
                   : interactive.replay   ? std::string(interactive.header.scene)
                                          : std::string();
    // A replay of a `--game` recording restores what the live session restored — the header's
    // `game.restored`, or nothing for one that started fresh — and never the state file, which the
    // live session overwrote at its end (fly_camera.h `SessionHeader::game_restored`).
    if (interactive.replay && interactive.header.has_game) {
      config.restore_from_header = true;
      config.restore = interactive.header.game_restored.is_object()
                           ? &interactive.header.game_restored
                           : nullptr;
    }
    std::string game_error;
    // The scene's props by name (game_props.h), before the module loads: its `on_load` names them,
    // and the scene itself is loaded only once there is a device. One schema read of the file.
    if (!options.scene.empty()) {
      Vector<renderer::SceneProp> props;
      if (!renderer::read_scene_props(options.scene, props, game_error)) {
        log::remove_sink(&stderr_sink);
        return fail("scene", game_error);
      }
      game.props().declare(props);
#if ENGINE_VIEW_ANIMATION
      // And its actors (game_props.h, ABI 5): the named instances that animate, which the module
      // may find in `on_load`. A build without animation declares none and the module hears
      // `Unsupported`.
      Vector<view::DeclaredActor> actors;
      if (!view::read_scene_actors(options.scene, options.animate, actors, game_error)) {
        log::remove_sink(&stderr_sink);
        return fail("scene", game_error);
      }
      // --player: the body is the actor `player`, with its fixed handle, so the module finds it in
      // `on_load` and a state file that kept it restores it (player.h `k_player_actor`).
      if (g_player != nullptr) {
        for (const view::DeclaredActor& a : actors) {
          if (a.name == view::k_player_name) {
            log::remove_sink(&stderr_sink);
            return fail("player", "the scene's instance " + std::to_string(a.instance) +
                                      " is named \"player\", which --player's body is called; "
                                      "rename it or leave out --player");
          }
        }
        actors.push_back(g_player->declared());
      }
      game.declare_actors(actors);
#endif
    }
#if ENGINE_VIEW_WORLD_SOUND
    // The game's sound (game_sound.h; S111): `--audio` resolved, the scene's `sound` block read
    // (the command line's scene, or a replay's header's) and the stage opened, before `on_load`.
    world_sound::AudioMode audio_mode = world_sound::AudioMode::Off;
    std::string audio_device;
    // A module's window is attended (S112-3, N1): the owner's launcher records frames with
    // `--benchmark` in the window they sit at, and that session is heard; under a test it is not.
    if (!view::resolve_audio(options.audio, audio_run(true, true, !config.scene.empty()),
                             audio_mode, audio_device, &game_error) ||
        !game_sound.open(audio_mode, audio_device, options.audio_out, config.scene,
                         interactive.header.params.tick_hz, &game_error)) {
      log::remove_sink(&stderr_sink);
      return fail("audio", game_error);
    }
    game.set_sound(game_sound.hooks());
    view::set_session_sound(&game_sound, false);  // the leaves measured when heard (M7)
#endif
    if (!game.start(config, interactive.map, interactive.header.params.tick_hz, &game_error)) {
      log::remove_sink(&stderr_sink);
      return fail("game", game_error);
    }
    g_game = &game;
    g_game_present = options.offscreen         ? std::string("offscreen")
                     : options.present.empty() ? std::string(options.vsync ? "auto" : "no-vsync")
                                               : options.present;
    std::fprintf(stderr, "engine-view: game: %s loaded\n", options.game.c_str());
    if (interactive.replay && interactive.header.has_game &&
        interactive.header.game_module != game.module_name()) {
      log::remove_sink(&stderr_sink);
      g_game = nullptr;
      return fail("replay", options.replay_input + " was recorded with the game module '" +
                                interactive.header.game_module + "' and --game names '" +
                                game.module_name() +
                                "'; another module would walk the recording somewhere else, so "
                                "it is refused");
    }
    // **The restored clock's ground** (game_runner.h `SavedSession`; roadmap P47): the scene's
    // ground at the time the saved run's last frame drew it and the time-lapse at its rate, unless
    // the command line says otherwise — before the scene is read, which builds the ground at it.
    // The sky's clock and the walker's scales are the runner's own (`set_clock`, `set_session`),
    // and the pose is the live header's (`live_header`); a replay's start is its recording's.
    if (const view::GameRunner::SavedSession* saved = game.restored_session(); saved != nullptr) {
      if (!options.ground_time_s.has_value() && saved->has_surface_time && !options.scene.empty())
        options.ground_time_s = saved->surface_time_s;
      if (!options.time_rate_given) options.settings.time_rate = saved->time_rate;
      // The world's rate as the keys had left it: the runner restores it (`set_clock`), and the
      // dunes ride it.
      options.world_rate = saved->world_rate;
    }
    game.set_time_rate(options.settings.time_rate);
  }
  // The HUD's ImGui context, for a game only: without one nothing of it exists.
  view::GameHudOverlay hud;
  if (g_game != nullptr && hud.create()) g_hud = &hud;
  // Whatever way the run below ends, the game is finished with it and forgotten before it goes.
  struct GameScope {
    ~GameScope() {
      g_hud = nullptr;
      g_game = nullptr;
    }
  } game_scope;
#endif
  // Every source of the rates has been read — the flags, a replay's header, a restored state — so
  // the dunes' motion takes its rate per real second from here (renderer/clocks.h).
  settle_world_rate(options);

  // The reference path never opens a window, so it comes before the display is even asked for,
  // and neither does the offscreen one.
  if (options.reference != 0) return run_reference(options);
  if (options.offscreen) {
    const int code = run_offscreen(options, interactive);
    log::remove_sink(&stderr_sink);
    return code;
  }

  std::string error;
  if (!window::init(&error)) {
    if (live) {
      // Said once, beside the reason, because the build may have no display backend at all
      // (ENGINE_WINDOW_BACKENDS=none on the headless server): a recording still replays there.
      std::fprintf(stderr,
                   "engine-view: --interactive needs a display to fly in; a recorded session "
                   "replays without one: --replay-input <log.jsonl> --offscreen\n");
    }
    return unavailable("no display", error);
  }
  const auto extensions = window::vulkan::instance_extensions();
  if (extensions.empty()) {
    window::shutdown();
    return unavailable("SDL has no Vulkan support here", "");
  }
  window::WindowDesc window_desc;
  window_desc.title = "engine-view";
  window_desc.width = options.width;
  window_desc.height = options.height;
  window_desc.borderless = options.borderless;
  window::Window window;
  if (!window.create(window_desc, &error)) {
    window::shutdown();
    return unavailable("cannot create a window", error);
  }
  // --fullscreen: the display's bounds without a mode change (window.md, "Borderless windows and
  // presentation"). The platform answers with a `Resized` the loop's first poll turns into a
  // swapchain of the display's size; a platform that refuses leaves the window as it was.
  if (options.fullscreen && !window.set_fullscreen(true)) {
    ENGINE_LOG_WARN(log_view, "the window could not go fullscreen; it stays windowed");
  }

  gfx::DeviceOptions device_options = device_options_of(options);
  device_options.instance_extensions = extensions.data();
  device_options.instance_extension_count = static_cast<u32>(extensions.size());
  gfx::Device device;
  if (!device.create(device_options, &error)) {
    window.destroy();
    window::shutdown();
    return unavailable("no Vulkan device", error);
  }
  device.set_lost_handler(view::on_device_lost, &g_report);  // T212 (session_records.h)
  if (!device.features().presentation) {
    const std::string why = std::string(device.adapter().name) + " cannot present";
    device.destroy();
    window.destroy();
    window::shutdown();
    return unavailable(why.c_str(), "");
  }

  int exit_code = 0;
#if ENGINE_VIEW_ANIMATION
  // Heap, and only when `--animate` asks: constructing an `ecs::SimWorld` builds a flecs world
  // with the engine's phases in it, and a run that draws a static mesh should pay nothing for a
  // capability it is not using (plan 11 §11.10).
  std::unique_ptr<AnimatedScene> animated;
  // A session's clock for it (animation.h): the session's tick observer, declared before the
  // session so it outlives it.
  AnimationTicks animation_ticks;
  // `--morph-animate`'s clips when `--animate` loaded none (a mesh with no skin): the library
  // alone, no world, because a weight curve is sampled on the frame's clock and ticks nothing.
  std::unique_ptr<animation::Library> morph_library;
#if ENGINE_VIEW_GAME
  // A game's actors (animation.h `GameActors`): after the world they act on, so they go first.
  view::GameActors game_actors;
  GameActorsScope game_actors_scope;
#endif
#endif
  VkSurfaceKHR surface = VK_NULL_HANDLE;
  gfx::Swapchain swapchain;
  renderer::EarlyPipelines early_resolve;  // R205: started at the scene file, taken at create
  renderer::SceneData scene_data;
  renderer::ResolvedSettings resolved;
  renderer::ResolvedSettings scene_requested;
  renderer::GpuScene scene;
  // The Efficiency pool a container-backed page source reads on, and the source itself. Two
  // workers: a page is three or four reads and the budget lets two pages a frame through, so more
  // threads would only queue deeper. The pool is built whatever the flags say, because a job
  // system with two workers costs two threads and one branch here would have to be undone the
  // moment anything else in this app wants one.
  jobs::JobSystem page_jobs(
      jobs::JobSystemConfig{.performance_workers = 1, .efficiency_workers = 2});
  view::SessionSoundJobs sound_jobs(page_jobs);  // the world sound's refresh on it (S122)
  renderer::FilePageSource page_source;
  renderer::SceneRenderer view_renderer;
  view::CollisionCopy collision_copy;  // T138: before the draw and the walker, which read it
  ViewMedium medium;  // brief-volumetrics: after the renderer, so it unregisters first
  ViewCollisionDraw collision_draw;  // P62: after the renderer, so it unregisters first
#if ENGINE_VIEW_WORLD
  // A streamed world, following the camera a frame behind: the loop below knows a frame's camera
  // only after it has begun the frame, and the tail changes between frames (world_view.h).
  view::ViewWorld view_world;
  renderer::Camera world_camera;
  bool world_camera_set = false;
#endif
  renderer::CameraPath window_path;  // --camera-path; empty keys: the orbit or the fly-in
  renderer::CameraPath scene_path;   // the scene file's own, read only to start a live session
  u64 rendered = 0;
  i64 started_ns = 0;
  i64 finished_ns = 0;
  bench::MachineState machine_start;
  bench::MachineState machine_end;
  bool captured = false;
  u32 window_capture_levels = 0;  // the summary's output.capture_levels
  u32 extent_width = options.width;
  u32 extent_height = options.height;
  // Read out of the GPU scene while it is alive, because the summary prints after it is gone.
  u64 deform_pool_bytes = 0;
  u64 deform_whole_mesh_bytes = 0;
  // The trees' sway (renderer.md, "The flora stage", "Streamed trees sway"): the summary's `flora`.
  std::string flora_text = "null";
  // The morph chain's summary numbers and the pose stage's per-frame array.
  u32 morph_channels = 0;
  u64 static_cache_bytes = 0;
  u32 static_cached_instances = 0;
  Vector<f32> morph_pose_weights;
  Vector<f32> morph_defaults;
#if ENGINE_VIEW_ANIMATION
  const anim::Clip* morph_clip = nullptr;  // a clip's weight curves: the animation capability's
#endif
  std::string morph_clip_text;  // the summary's `morph_clip`: which clip the pose stage played
  u64 template_bytes = 0;
  u64 rt_bytes = 0;
  // What the scene's geometry would cost uploaded whole against what the page pool, its staging
  // ring and the always-resident tables actually cost: the pool's own accounting of the device
  // memory streaming saves, beside the driver's `gpu_memory` estimate of the whole process.
  u64 geometry_bytes = 0;
  u64 stream_bytes = 0;
  u64 texture_bytes = 0;  // the materials' textures on the device (texture.md)
  u32 textures_built = 0;
  u32 textures_decoded = 0;
  // The (mesh, image) references that took a texture the scene already held, and the device bytes
  // their own uploads would have taken (renderer.md, "One upload per distinct image").
  u32 textures_shared = 0;
  u64 texture_bytes_saved = 0;
  u32 normal_variance_textures = 0;  // R97: normal maps uploaded with their variance chain
  u64 normal_variance_bytes = 0;
  std::string views_text = "{}";
  std::string streaming_text =
      write_json(streaming_summary(renderer::StreamStats{}), JsonWriteOptions{.pretty = false});
  std::string anim_text = "null";
  // The dune field's time-lapse (`--time-rate`): as offscreen, a sixtieth of a second of real time
  // a frame, so the window and a `--frames` run evaluate the same boundaries. The rings
  // (`--terrain-rings`) or the world's tiles (`--terrain-tiles`) with it, in the renderer's
  // `MovingGround` (request.h), which outlives the GPU scene's use of them.
  renderer::MovingGround ground;
  renderer::Camera terrain_camera;  // the camera the rings follow: the last frame's
  renderer::TerrainMotion& time_lapse = ground.motion();
  std::string time_lapse_text = "null";
  // The sun's day (renderer.md, "The sun's day"): its clock is this loop's, advanced by each
  // frame's simulated seconds at a rate `[` and `]` change in an interactive window.
  view::SunDay sun;
  view::WorldDay world;
  std::string sun_text = "null";
  std::string medium_text = "null";  // brief-volumetrics
  // A sky's clock and exposure (renderer.md, "One world clock", "Exposure"): `--time-of-day`'s
  // offset, and what `-`, `=` and `0` asked of the exposure on top of the run's.
  f64 sky_offset = 0.0;
  renderer::ExposureRequest exposure_keys;
  u32 skinned_instances = 0;
  u32 joint_matrices = 0;
  std::string clip_text;
  // ---- the interactive camera (fly_camera.h), with --interactive or --replay-input ----------
#if ENGINE_VIEW_WATER
  Wading wading;  // brief-water: the water the walker wades in (S63), outliving it
#endif
  view::Walker walker;  // the walk mode (walk.h): outlives the session, which points at it
  const WalkerScope walker_scope;  // `g_walker` cleared before the walker goes (S91)
  view::WalkProbe walk_probe;      // the records' `walk` (walk.h)
  scene::FrameWalk walked;
  view::FlySession session;
  view::EdgeEvents edge;               // live: converted this frame, fed at the next tick
  input::InputLog recording;           // --record-input
  view::FramePacing pacing;            // the title's last-frame and p99 numbers
  Vector<scene::FrameRecord> records;  // --benchmark
  // What a lost device's turn writes (T212, session_records.h): the records and the recording,
  // stamped as `save_recording` stamps it; cleared before these locals go.
  RecordingStamp lost_stamp{&interactive, &session};
  view::RecordingJournal journal;  // T216: the recording on disk as it goes (session_records.h)
  view::lost_records() = {
      &records,        options.benchmark, &recording, options.record_input,
      stamp_recording, &lost_stamp,       false,      &session.trajectory().markers,
      &journal.file};
  const view::LostRecordsScope lost_scope;
  std::string interactive_text = "null";
  // An injected run never takes the real pointer: it happens on somebody's desktop, and its
  // capture is only the edge's decision about which motion is looking. It starts as a window with
  // the focus would — holding it — and then follows the log's clicks and Escapes alone, never the
  // desktop's focus, so what its Escape does is a function of the log.
  const bool grab_pointer = options.inject_input.empty();
  // The edge converts pointer motion only while this is true (apps.md, "--interactive": a click
  // or the window gaining focus takes the pointer, Escape gives it back, and Escape with it given
  // back ends the session).
  bool pointer_captured = live && !grab_pointer;
  bool pointer_grabbed = false;  // what the window was last asked for
  // Which motion is looking (window_input.h): the capture, and in a window that takes the pointer,
  // only motion reported after relative mode came on.
  view::PointerGate pointer_gate;
  pointer_gate.takes_pointer = grab_pointer;
  bool hdr_metadata_set = false;  // the HDR chain carries HDR10 metadata (E39)
  // The load in the window (WindowLoad; apps.md, "The loading presentation"): the presenter goes
  // before the swapchain it presents to, and the record of what the load did outlives the loop.
  view::StartupTrace& startup = view::startup_trace();
  WindowLoad load;
  std::string load_plan_path;    // <ddc>/startup/<scene key>.json, or empty
  std::string load_plan_source;  // "the previous run", or why the stages are equally weighted
  bool load_ready = false;       // the ready milestone has been reached: the overlay is gone
  i64 load_ready_ns = 0;
  i64 load_controllable_ns = 0;
  const u32 load_ready_rung = std::min(game_ready_milestone(), view::k_startup_milestone_count - 1);

  // Everything below unwinds through this block so the destruction order stays in one place.
  do {
    if (!window::vulkan::create_surface(window, device.handles().instance, surface, &error)) {
      exit_code = fail("surface", error);
      break;
    }
    gfx::SwapchainDesc swapchain_desc;
    swapchain_desc.surface = surface;
    swapchain_desc.width = window.pixel_width();
    swapchain_desc.height = window.pixel_height();
    swapchain_desc.vsync = options.vsync;
    swapchain_desc.present_mode = vk_present_mode(options.present);
    swapchain_desc.min_image_count = options.swapchain_images;
    // `--present-bits`: 10 bits a channel where the surface offers them (auto, or 10), else 8; the
    // renderer's colour target follows the swapchain below, so the picture is quantized once, at
    // the depth the display takes (renderer.md, "The output encode").
    swapchain_desc.color_bits = options.present_bits == 8 ? 8u : 10u;
    // `--present-format hdr10|scrgb` (E39): that format and colour space exactly, or a refusal
    // that names what the surface offers.
    swapchain_desc.present_format = options.present_format;
    // The pacer waits on present ids; a measured session asks for display times as well, unless
    // `--no-present-timing` says not to (on this project's driver a chain with them paces FIFO
    // differently, which a before-and-after has to be able to leave out).
    swapchain_desc.present_wait = options.pace != "off";
    swapchain_desc.timing = (options.interactive || options.windowed) &&
                            !options.benchmark.empty() && options.present_timing;
    if (!swapchain.create(device, swapchain_desc, &error)) {
      exit_code = fail(hdr_output ? "present format" : "swapchain", error);
      break;
    }
    if (hdr_output) {
      // The display the HDR picture is drawn for: what Windows reports for the output the window
      // is on (DXGI's peak and black, the SDR white level as paper white), under the flags and the
      // tunables (`renderer::display_levels`); and the HDR10 metadata that says the picture is
      // already fitted to that peak. Read only here, so an SDR run asks the display nothing.
      Vector<gfx::DisplayOutput> outputs;
      std::string why;
      i32 cx = 0;
      i32 cy = 0;
      if (gfx::display_outputs(outputs, &why)) {
        if (!window.desktop_center(cx, cy)) cx = cy = 0;
        if (const gfx::DisplayOutput* o = gfx::output_at(outputs, cx, cy)) {
          options.settings.display_peak_nits = o->max_luminance;
          options.settings.display_paper_white_nits = o->sdr_white_nits;
          options.settings.display_min_nits = o->min_luminance;
          ENGINE_LOG_INFO(log_view, "the display", log::field("output", o->name),
                          log::field("hdr", o->hdr), log::field("max_nits", o->max_luminance),
                          log::field("sdr_white_nits", o->sdr_white_nits));
        }
      } else {
        ENGINE_LOG_INFO(log_view, "the display reports nothing", log::field("reason", why));
      }
      const renderer::DisplayLevels levels = renderer::display_levels(options.settings);
      hdr_metadata_set = swapchain.set_hdr_metadata(gfx::hdr10_metadata(
          levels.peak_nits, options.settings.display_min_nits, levels.paper_white_nits));
    }
    if (options.present_bits == 10 && gfx::display_bits(swapchain.format()) != 10) {
      ENGINE_LOG_WARN(log_view, "--present-bits 10: the surface offers no 10-bit format; 8 bits",
                      log::field("format", gfx::format_name(swapchain.format())));
    }
    ENGINE_LOG_INFO(log_view, "presenting",
                    log::field("format", gfx::format_name(swapchain.format())),
                    log::field("bits", gfx::display_bits(swapchain.format())),
                    log::field("ten_bit_offered", swapchain.offers_ten_bit()),
                    log::field("dither", options.settings.dither));
    if (!options.capture.empty() && !swapchain.transfer_src()) {
      exit_code = fail("capture", "the surface does not allow reading presented images back");
      break;
    }

    // ---- the loading presentation (WindowLoad above; apps.md, "The loading presentation") ------
    // The plan from the last run of this scene (its stages' times), or equal weights; the progress
    // record follows it from here, the main thread's stages pump, and the first loading frame is
    // up before anything is read.
    load.window = &window;
    load.show = options.loading_overlay;
    load.game_draws = game_draws_loading();
    load.started_ns = time::monotonic_ns();
    {
      std::string why;
      if (!load.presenter.create(device, swapchain, &why)) {
        ENGINE_LOG_WARN(log_view, "no loading frames; the window waits blank",
                        log::field("reason", why));
      }
      if (load.show) (void)load.overlay.create();
#if ENGINE_VIEW_GAME
      if (load.game_draws) (void)load.game_hud.create();
#endif
      load_plan_path = window_load_plan_path(options);
      const profiling::ProgressPlan plan = view::load_progress_plan(
          load_plan_path, view::k_load_stages,
          std::span<const char* const>(view::k_startup_milestones, view::k_startup_milestone_count),
          &why);
      load_plan_source = why;
      (void)profiling::progress_start(plan);
      profiling::progress_milestone("main");
      startup.milestone("device");
      // `--load-on-main` is the load as it was: nothing pumps until the hand-over.
      if (!options.load_on_main) profiling::progress_set_pump(&WindowLoad::pump_fn, &load);
      load.pump();
    }

    // The scene: the file's meshes and instances, a grid of one mesh, or the heightfield.
    renderer::SceneDesc desc;
    // **The load's CPU stages, on the load thread** (WindowLoad::run): the scene file, the clips,
    // the meshes, the settings against them and the ground's first layout. Nothing here touches the
    // window or the device's queue; a failure says why and the session ends as it always did.
    const auto load_cpu = [&]() -> bool {
      if (options.test_slow_load_ms != 0) {
        ENGINE_STARTUP_STAGE("test slow load");
        std::this_thread::sleep_for(std::chrono::milliseconds(options.test_slow_load_ms));
      }
      profiling::TraceStage scene_file_stage("scene file", options.scene);
      desc.procedural = options.procedural == "shredded-atlas"
                            ? renderer::Procedural::shredded_atlas
                            : renderer::Procedural::heightfield;
      desc.lod = options.lod;
      desc.heightfield_grid = options.grid;
      desc.grid_instances = options.grid_instances;
      desc.ddc = options.ddc;
      desc.materials = options.materials;
      desc.cache = options.cache;
      desc.stream = options.settings.stream;  // keep the page table for the residency manager
      if (!options.scene.empty()) {
        renderer::SceneFileOptions file_options;
        file_options.overlay = options.overlay;
        file_options.world = options.world;
        file_options.world_instances = options.world_instances;
        renderer::scene_file_options(request_of(options), file_options);  // `--ground-time`
        file_options.live_water = view::live_water_claims(!desc.stream);   // R266
        if (!renderer::read_scene_file(options.scene, file_options, desc, error)) {
          exit_code = fail("scene", error);
          return false;
        }
        read_rules(options, desc);
        renderer::start_early_resolve(early_resolve, device, desc, options.settings,
                                      swapchain.format(), options.shaders);
      } else {
        desc.meshes.push_back(options.mesh);  // empty: the procedural heightfield
      }
      if (options.world && !desc.world.enabled) {
        exit_code = fail("world", "--world streams a scene file's ruins; name one with --scene");
        return false;
      }
      // The flags' own conflicts were refused before anything was read; these are the file's.
      if (desc.world.enabled && (options.verify_occlusion || options.animate ||
                                 options.morph_animate || options.reference != 0)) {
        exit_code = fail("world",
                         "the scene file's \"world\" block streams its instances between frames, "
                         "which --verify-occlusion, --animate, --morph-animate and --reference do "
                         "not draw");
        return false;
      }
      scene_file_stage.end();

      append_player(desc);  // --player: the body at the end of the whole read (player.h)
#if ENGINE_VIEW_ANIMATION
      // ---- the animated world, part one: the clips, and which instances play them --------------
      profiling::TraceStage clips_stage("animation clips");
      if (!view::prepare_animation(animated, desc, animation_options(options), error)) {
        exit_code = fail("clips", error);
        return false;
      }
      clips_stage.end();
#endif

      keep_game_actors(desc);  // the declared actors stay in the prefix (W78)
      desc.measure_leaves = view::sound_hears_world();  // the leaves only when heard (S112-2)
      profiling::TraceStage load_stage("load scene");
      if (!renderer::load_scene(desc, scene_data, error)) {
        exit_code = fail("mesh", error);
        return false;
      }
      load_stage.end();
      startup.milestone("scene_loaded");
      view::attach_solo_scene(scene_data);  // a module-less session hears its crowns (S112-2)
      profiling::TraceStage attach_stage("attach");
      look_overrides(options, scene_data);  // `--sky-disc-scale`
      if (!attach_game_scene(scene_data, error)) {
        exit_code = fail("game", error);
        return false;
      }
      sky_offset = sky_offset_s(options, scene_data);
      // A budget as a fraction of what this scene's pages come to, which cannot be known until the
      // page table has been built, is `renderer::settings_for`'s, below, with the morph weights.
      // A camera path, read against the scene it flies over: a key may hold a height above its
      // terrain. With no `--frames` the window flies the path once at its own rate and closes.
      if (!options.camera_path.empty()) {
        if (!renderer::read_camera_path(options.camera_path,
                                        scene_data.terrain.enabled ? &scene_data.terrain : nullptr,
                                        window_path, error)) {
          exit_code = fail("camera path", error);
          return false;
        }
        // An interactive session only starts at the path's first camera; it ends when it ends.
        if (options.frames == 0 && !interactive.on) options.frames = window_path.frame_count();
      }
      // A live session given neither a path nor `--start` begins where the scene's own path does
      // (`Scene.camera_path`), which is where the scene is meant to be seen from; nothing flies it.
      if (live && options.camera_path.empty() && !options.start_given &&
          !desc.camera_path.empty()) {
        if (!renderer::read_camera_path(desc.camera_path,
                                        scene_data.terrain.enabled ? &scene_data.terrain : nullptr,
                                        scene_path, error)) {
          exit_code = fail("camera path", desc.camera_path + ": " + error);
          return false;
        }
      }

#if ENGINE_VIEW_ANIMATION
      // ---- part two: the entities, their clips, and the bounds a moving character needs --------
      if (animated) {
        if (!view::attach_instances(*animated, desc, scene_data, animation_options(options),
                                    error)) {
          exit_code = fail("animate", error);
          return false;
        }
        skinned_instances = animated->instances;
        joint_matrices = static_cast<u32>(animated->system.joint_matrices().size());
        clip_text = animated->clip_name;
        // The summary is a JSON line, so a clip name with a quote or a backslash in it would break
        // whatever reads it. Names come from a file nobody here wrote; replace rather than escape,
        // since this is a label and not an identifier.
        for (char& c : clip_text) {
          if (c == '"' || c == '\\' || static_cast<unsigned char>(c) < 0x20) c = '_';
        }
        ENGINE_LOG_INFO(
            log_view, "animated", log::field("instances", animated->instances),
            log::field("clip", animated->clip_name), log::field("joints", animated->joints),
            log::field("joint_matrices", joint_matrices), log::field("speed", options.anim_speed));
      }
#endif
      // The settings against the loaded scene — the page budget's percentage and the morph weights
      // — through the renderer's function, which `render.*` calls too.
      if (!renderer::settings_for(request_of(options), scene_data, options.settings, &error)) {
        exit_code = fail("settings", error);
        return false;
      }
      renderer::resolve_settings(options.settings, device.features(), &scene_data, resolved);
      report_device(device, resolved, options.width, options.height);
      const renderer::RenderAvailability availability =
          renderer::check_availability(resolved, device.features());
      if (availability != renderer::RenderAvailability::Ok) {
        const std::string why = renderer::unavailable_reason(availability, device);
        exit_code = unavailable(why.c_str(), "");
        return false;
      }
      // The time-lapse's pool, and the terrain rings round where the camera starts (a path's first
      // frame, the scene's own path's, or the orbit's): built before the GPU scene, which reserves
      // their slots. A camera that starts elsewhere re-centres them in its first frames. A window's
      // pool leaves the frame's thread CPUs of its own (`renderer::terrain_window_workers`, which
      // `MovingGround::prepare` reads for a window).
      terrain_camera =
          !window_path.keys.empty()
              ? renderer::camera_path_frame(window_path, 0, window_path.frame_count())
          : !scene_path.keys.empty()
              ? renderer::camera_path_frame(scene_path, 0, scene_path.frame_count())
              : renderer::orbit_camera(scene_data.center, scene_data.radius, options.orbit, 0);
      // An interactive session starts where its header says — `--start`, a replay's recorded start
      // — and the first layout is built round that, not round the orbit: on the endless desert the
      // orbit is the old erg's centre, and a session started 2 km from it began with a whole ring
      // to rebuild behind its frames, the camera at 100 m/s outrunning each catch-up for its first
      // tens of seconds (the owner's first flight, 2026-10-02). A live header is built here for
      // that reason, where the scene's bounds and the paths are known.
      if (interactive.on) {
        if (!interactive.replay) {
          const renderer::CameraPath* start_path = !window_path.keys.empty()  ? &window_path
                                                   : !scene_path.keys.empty() ? &scene_path
                                                                              : nullptr;
          interactive.header = live_header(options, scene_data, start_path);
        }
        terrain_camera.position = interactive.header.start.position;
      }
      attach_stage.end();
      profiling::TraceStage ground_stage("ground prepare");
      if (!ground.prepare(scene_data, resolved, terrain_camera, &error, /*window=*/true,
                          options.height)) {
        exit_code = fail(ground.stage(), error);
        return false;
      }
      return true;
    };
    if (!load.run(options.load_on_main, load_cpu)) break;
    if (load.quit) {  // closed while loading: the session ends as a closed window's does
      g_report.reason = "closed";
      break;
    }

    // ---- the device's stages, on this thread, pumping between their slices ----------------------
    view::copy_collision_geometry(scene_data, interactive.on ? &interactive.header.walk : nullptr,
                                  options.collision_draw, collision_copy);  // before create (W51-4)
    profiling::TraceStage gpu_scene_stage("gpu scene");
    scene_requested = resolved;
    // W51-3: the upload-only streams go inside `create`, as `release_host_geometry` would after it.
    if (!scene.create(device, scene_data, resolved, &error, ground.level_set(),
                      resolved.stream ? nullptr : &scene_data)) {
      exit_code = fail("scene", error);
      break;
    }
    resolved = scene.resolved();
    gpu_scene_stage.end();
    startup.milestone("gpu_scene");
    view::attach_session_surf(scene.surf_table(), scene_data);  // the surf heard (S113)
    // The pose stage's per-frame array and the defaults it is refilled from, sized once.
    if (options.morph_animate && scene.morphed()) {
      morph_pose_weights.resize(scene.morph_channel_count(), 0.0f);
      morph_defaults.resize(scene.morph_channel_count(), 0.0f);
      for (u32 c = 0; c < scene.morph_channel_count(); ++c)
        morph_defaults[c] = scene_data.lod.mesh.morph_channels[c].default_weight;
#if ENGINE_VIEW_ANIMATION
      // The clips `--animate` already loaded when there are any; otherwise the mesh files' own,
      // which is the case for a morph-only file — it has no skin, so `--animate` refuses it.
      const animation::Library* clips = animated ? &animated->library : nullptr;
      if (clips == nullptr) {
        morph_library = std::make_unique<animation::Library>();
        view::load_morph_clips(*morph_library, desc);
        clips = morph_library.get();
      }
      const u32 index = view::find_morph_clip(*clips, options.morph_clip);
      if (index != animation::Library::k_not_found) {
        morph_clip = &clips->clip_data(index);
        morph_clip_text = clips->clip(index).name;
        for (char& c : morph_clip_text) {
          if (c == '"' || c == '\\' || static_cast<unsigned char>(c) < 0x20) c = '_';
        }
        ENGINE_LOG_INFO(log_view, "morph clip", log::field("clip", clips->clip(index).name),
                        log::field("weight_tracks", morph_clip->weight_tracks.size()),
                        log::field("duration", morph_clip->duration));
      } else if (!options.morph_clip.empty()) {
        exit_code = fail("morph", "--morph-animate: no clip named '" + options.morph_clip +
                                      "' has weight tracks");
        break;
      }
      const bool found_clip = morph_clip != nullptr;
#else
      const bool found_clip = false;  // weight tracks live in clips, which are that capability's
#endif
      if (!found_clip) {
        ENGINE_LOG_WARN(log_view, "--morph-animate found no weight tracks",
                        log::field("channels", scene.morph_channel_count()));
      }
    }
    morph_channels = scene.morph_channel_count();
    static_cache_bytes = scene.static_cache_bytes();
    static_cached_instances = scene.static_cached_instances();
    deform_pool_bytes = scene.deform_pool_bytes();
    deform_whole_mesh_bytes = scene.deform_whole_mesh_bytes();
    flora_text = write_json(flora_summary(scene), JsonWriteOptions{.pretty = false});
    template_bytes = scene.template_bytes();
    rt_bytes = scene.rt_bytes();
    geometry_bytes = scene.geometry_bytes();
    stream_bytes = scene.stream_bytes();
    texture_bytes = scene.texture_bytes();
    textures_built = scene.textures_built();
    textures_decoded = scene.textures_decoded();
    textures_shared = scene.textures_shared();
    texture_bytes_saved = scene.texture_bytes_saved();
    normal_variance_textures = scene.normal_variance_textures();
    normal_variance_bytes = scene.normal_variance_bytes();
    // Where a streamed page's bytes come from. Attaching the container-backed source is also what
    // releases the merged host streams, so it happens here, after the upload and before the
    // renderer that will read from it.
    if (resolved.stream && options.page_source != Options::PageSource::host) {
      std::string why;
      // Which source won is reported by the summary out of `StreamStats::from_file`, not from
      // here; there is nothing to record on success.
      if (!renderer::attach_page_source(scene_data, scene, page_jobs, page_source, &why)) {
        if (options.page_source == Options::PageSource::file) {
          exit_code = fail("page source", why);
          break;
        }
        ENGINE_LOG_INFO(log_view, "geometry pages stream from host memory",
                        log::field("reason", why));
      }
    }
    view::memory_report().take("uploaded", &device, &scene);  // host copy and device both held
    if (!resolved.stream || page_source.valid())  // uploaded: what nobody reads goes (walk.h)
      view::release_host_geometry(scene_data);
    renderer::SceneRenderer::Desc renderer_desc;
    renderer_desc.page_source = page_source.valid() ? &page_source : nullptr;
    renderer_desc.width = swapchain.extent().width;
    renderer_desc.height = swapchain.extent().height;
    renderer_desc.color_format = swapchain.format();
    // The swapchain's colour space says how the display reads it: HDR10's PQ, scRGB's linear
    // light, or the SDR curve (E39).
    renderer_desc.display = swapchain.surface_color_space() == gfx::ColorSpace::Hdr10St2084
                                ? gfx::DisplayEncoding::Pq
                            : swapchain.surface_color_space() == gfx::ColorSpace::ExtendedSrgbLinear
                                ? gfx::DisplayEncoding::ScRgb
                                : gfx::DisplayEncoding::Sdr;
    renderer_desc.frames_in_flight = options.frames_in_flight;
    renderer_desc.offscreen = false;  // the swapchain image is the target
    renderer_desc.shader_manifest = options.shaders;
    renderer_desc.early = &early_resolve;
    // The layout the flags asked for, over the swapchain. The monitor geometry of a surround is
    // derived from the target (a third of its width each, no bezel correction) unless a caller of
    // the module fills `Surround3` in; engine-view exposes the yaw, which is the parameter a
    // player actually has to set.
    renderer_desc.views = renderer::view_set_desc(resolved.settings);
    profiling::TraceStage renderer_stage("renderer");
    if (!view_renderer.create(device, scene, scene_requested, renderer_desc, &error)) {
      exit_code = fail("renderer", error);
      break;
    }
    if (!start_medium(medium, device, view_renderer, scene_data, options, error)) {
      exit_code = fail("medium", error);  // brief-volumetrics
      break;
    }
    if (!start_collision_draw(collision_draw, device, view_renderer, scene_data, options, error,
                              collision_copy.get())) {
      exit_code = fail("collision-draw", error);  // P62
      break;
    }
    if (!view::live_water_load(scene_data, options.scene, device, view_renderer, &error)) {
      exit_code = fail("live water", error);  // W191 (live_water_view.h)
      break;
    }
    renderer_stage.end();
    // In a window the fields are never waited for: a late one holds the surface where it is, and
    // a re-centre's chunks are uploaded a few a frame and swapped in when they are all there.
    profiling::TraceStage ground_start_stage("ground start");
    if (!ground.start(scene, resolved, false, &error)) {
      exit_code = fail(ground.stage(), error);
      break;
    }
    ground_start_stage.end();
#if ENGINE_VIEW_WORLD
    profiling::TraceStage world_stage("world create");
    if (scene_data.world.enabled || ground.tiles() != nullptr) {
      if (!view_world.create(scene_data, view_renderer, &error, ground.tiles())) {
        exit_code = fail("world", error);
        break;
      }
      attach_world_to_game(view_world);
      if (!options.world_log.empty() && !view_world.open_log(options.world_log, &error)) {
        exit_code = fail("world-log", error);
        break;
      }
    }
    world_stage.end();
#endif
    extent_width = view_renderer.width();
    extent_height = view_renderer.height();
    ENGINE_LOG_INFO(log_view, "ready", log::field("clusters", scene_data.cluster_count()),
                    log::field("leaf_clusters", scene_data.leaf_count()),
                    log::field("triangles", scene_data.lod.leaf_triangle_count),
                    log::field("lod_levels", scene_data.lod.level_cluster_counts.size()),
                    log::field("build_ms", static_cast<f64>(scene_data.build_ns) / 1.0e6),
                    log::field("raster", renderer::raster_name(resolved.settings.raster)),
                    log::field("occlusion", resolved.occlusion),
                    log::field("shadows", renderer::resolved_shadow_name(resolved)),
                    log::field("cone", resolved.settings.cone),
                    log::field("mesh_primitives", scene_data.mesh_primitives),
                    log::field("materials", scene.material_count()),
                    log::field("meshes", scene_data.parts.size()),
                    log::field("instances", scene.instance_count()),
                    log::field("pairs", scene.pair_count()),
                    log::field("deform", renderer::deform_name(resolved.settings)),
                    log::field("rt_templates", resolved.settings.rt_templates),
                    log::field("views", renderer::view_layout_name(resolved.settings.views)),
                    log::field("view_count", view_renderer.views().size()),
                    log::field("width", extent_width), log::field("height", extent_height));

    // What else the machine is doing, before the first frame and after the last: the summary is
    // read as a measurement, and on this project's development box it is often taken beside a
    // GPU job and several parallel builds (docs/subsystems/bench.md). The sampler sleeps for its
    // CPU window and spawns a process for the GPU reading, so both samples sit outside the timed
    // region and cost the run nothing. `--wait-quiet` waits for a quiet machine first, as a
    // flythrough's timed pass does.
    // On the load thread too: the sample sleeps for its window and a quiet wait can take seconds.
    (void)load.run(options.load_on_main, [&] {
      machine_start = options.wait_quiet_s > 0
                          ? wait_for_quiet(options.wait_quiet_s)
                          : bench::sample_machine_state(bench::k_sample_window_ms);
      return true;
    });

    // ---- the interactive camera: its header, its clock, and where it ends ----------------------
    // A live session's header is built here, where the scene's bounds and the camera path are
    // known; a replay's came out of its log. `session_end` is the tick a replay or an injected
    // session stops at, and 0 for somebody at the window, whose session ends when they close it.
    u64 session_end = 0;
    profiling::TraceStage session_stage("session");
    if (interactive.on) {
      // (A live session's header was built above, before the terrain's first layout.)
      // The walker, on the scene as loaded and the ground as the first frame draws it; with the
      // header's numbers, so a replay walks with the recording's (walk.h).
      if (!walker.start(interactive.header.walk, interactive.header.params.tick_hz, scene_data,
                        &error, ground.tile_source(), collision_copy.get())) {
        exit_code = fail("walk", error);
        break;
      }
      walk_probe.start(walker, ground.tile_source());
      walker.set_drawn(drawn_ground(time_lapse, scene_data));
#if ENGINE_VIEW_WATER
      wading.attach(scene_data, walker);  // brief-water: wading (S63; water.md)
#endif
      session.set_walker(&walker);
      g_walker = &walker;  // its doors' leaves drawn (S91)
      if (interactive.header.walking && !walker.available()) {
        std::fprintf(stderr, "engine-view: nothing to walk on here (%s); flying\n",
                     walker.why().c_str());
      }
#if ENGINE_VIEW_GAME
      // The day's rate as the window's sun starts it (below), so a live game and its offscreen
      // replay keep the same clock.
      {
        const renderer::FrameClock start = frames_clock(options, scene_data);
        attach_game(session, sky_offset, start.sun_rate, start.world_rate, scene_data, walker);
      }
#endif
      chain_player(session);  // the body stands before the module's tick (player.h)
      // ABI 7's hand-over: a module that asked for a milestone later than the walker's first tick
      // is held until it (below, in the loop); a replay holds it to the tick the recording says.
      if (interactive.replay) {
        if (interactive.header.game_release_tick != 0)
          game_hold(interactive.header.game_release_tick);
      } else if (game_ready_milestone() > k_controllable_rung) {
        game_hold(0);
      }
#if ENGINE_VIEW_ANIMATION
      // The scene's characters on the session's tick, after the game's observer, which it chains:
      // the same world at the same ticks as an offscreen replay of this session.
      const u32 session_hz =
          interactive.header.params.tick_hz > 0 ? interactive.header.params.tick_hz : 240u;
      if (animated) animation_ticks.attach(session, *animated, view_renderer, session_hz);
#if ENGINE_VIEW_GAME
      if (!attach_game_actors(game_actors, animated.get(), animation_ticks, desc, session_hz,
                              error)) {
        exit_code = fail("actors", error);
        break;
      }
#endif
#endif
      view::live_water_attach(  // W191: the world's 60 Hz steps on the session's ticks
          session, interactive.header.params.tick_hz > 0 ? interactive.header.params.tick_hz : 240u,
          &world.rate);
      if (!session.start(interactive.map, interactive.header, &error)) {
        exit_code = fail("interactive", error);
        break;
      }
      session_end = interactive.replay ? interactive.header.ticks : interactive.inject_end;
      if (!options.benchmark.empty()) records.reserve(1u << 14);  // a minute at 240 Hz
      ENGINE_LOG_INFO(log_view, "interactive", log::field("replay", interactive.replay),
                      log::field("tick_hz", interactive.header.params.tick_hz),
                      log::field("speed", interactive.header.params.speed),
                      log::field("map", interactive.map.hash()));
    }
    session_stage.end();
    // The hand-over: the presenter's last frame is up; from the next the renderer draws, with the
    // loading overlay over the scene until the ready milestone (the loop below).
    profiling::progress_set_pump(nullptr, nullptr);
    load.pump();
    load.presenter.destroy();
#if ENGINE_VIEW_GAME
    load.game_hud.destroy();
#endif
    load.overlay.destroy();
    const u32 session_hz =
        interactive.header.params.tick_hz > 0 ? interactive.header.params.tick_hz : 240u;
    // The ticks come from a fixed-step clock fed with wall time: a frame runs however many ticks
    // are due, none when it came sooner than one and several after a slow one — capped at a
    // quarter of a second's worth, past which a stall is dropped rather than flown through.
    FixedStepClock clock(session_hz, session_hz / 4 > 0 ? session_hz / 4 : 1u);
    i64 clock_ns = 0;
    u32 replay_cursor = 0;
    u32 inject_cursor = 0;
    u32 capture_seen = 0;
    // The time-lapse keys' presses acted on so far (fly_camera.h, `ViewControl`), whether an
    // Escape asked the session to end, and whether the title has something new to say.
    u32 control_seen[view::k_view_controls] = {};
    u32 modes_seen = 0;   // the walk mode's switches acted on (a console line and the title)
    u32 camera_seen = 0;  // the same for first person and third person (P53)
    bool exit_requested = false;
    // **The run's end, seen** (`--on-end`, game_result_panel above): a live window stays on the
    // result panel when its module ends the run — the default for somebody at the window; an
    // injected session ends at `end_run` as a replay does unless `--on-end panel` says otherwise.
    const bool end_panel = interactive.on && !interactive.replay && options.on_end != "quit" &&
                           (options.on_end == "panel" || interactive.injected.events().empty());
#if ENGINE_VIEW_GAME
    g_hud_end_panel = end_panel;
#endif
    bool end_announced = false;
    // The HUD's font follows the picture's height and the display's scale (game_hud.h): read here
    // and again when the window is resized or moved to another display, never per frame.
    set_hud_display_scale(window.display_scale());
    bool title_dirty = true;
    char shown_title[512] = "";  // the title's size (below)
    sun.start(options.sun_rate.value_or(renderer::sun_rate_tunable()));
    world.start(options.world_rate.value_or(1.0));
    // The dunes ride the world clock: their motion runs at `--time-rate` times the world's rate,
    // and a change of the world's rate goes through `TerrainMotion::set_rate`, whose rules are
    // what keeps the sand from stepping. A game's world rate is the runner's (`game_clock`).
    const auto follow_world_rate = [&]() -> bool {
      if (!time_lapse.active()) return false;
      const f64 next = options.time_rate_base * world.rate;
      return next != time_lapse.config().rate && time_lapse.set_rate(next);
    };
    // One press of a rate key: a rung of its ladder (time_controls.h), and one console line when
    // that changed a rate — `[`/`]` the day's length, `,`/`.` the world's rate. True when a rate
    // changed.
    const auto step_rate = [&](view::ViewControl control) -> bool {
      // A sky's exposure (renderer.md, "Exposure"): `-` and `=` half a stop darker and brighter
      // — on the rule's compensation, or on the fixed value when it is held — and `0` holds the
      // exposure at the value the last frame was drawn at, or lets the rule have it back.
      if (control == view::ViewControl::exposure_darker ||
          control == view::ViewControl::exposure_brighter ||
          control == view::ViewControl::exposure_hold) {
        if (!view_renderer.sky().active()) {
          std::fprintf(stderr, "engine-view: the exposure keys need a scene with a sky\n");
          return false;
        }
        if (control == view::ViewControl::exposure_hold) {
          exposure_keys.fixed = !exposure_keys.fixed;
          exposure_keys.ev100 = view_renderer.stats().sky.ev100;
          if (exposure_keys.fixed) {
            std::fprintf(stderr, "engine-view: exposure held at EV100 %.2f\n",
                         static_cast<f64>(exposure_keys.ev100));
          } else {
            std::fprintf(stderr, "engine-view: exposure follows the sky again (%+.1f stops)\n",
                         static_cast<f64>(exposure_keys.compensation_ev));
          }
          return true;
        }
        const f32 stops = control == view::ViewControl::exposure_brighter ? 0.5f : -0.5f;
        if (exposure_keys.fixed) {
          exposure_keys.ev100 -= stops;
          std::fprintf(stderr, "engine-view: exposure held at EV100 %.2f\n",
                       static_cast<f64>(exposure_keys.ev100));
        } else {
          exposure_keys.compensation_ev += stops;
          std::fprintf(stderr, "engine-view: exposure %+.1f stops on the sky's rule\n",
                       static_cast<f64>(exposure_keys.compensation_ev));
        }
        return true;
      }
      const bool up =
          control == view::ViewControl::sun_faster || control == view::ViewControl::dunes_faster;
      char was_text[32];
      char now_text[32];
      char day_was_text[32];
      if (control == view::ViewControl::sun_slower || control == view::ViewControl::sun_faster) {
        const f64 was = sun.rate;
        const f64 next = view::ladder_step(view::k_sun_ladder, was, up);
        if (!sun.set_rate(next)) return false;
        std::fprintf(stderr, "engine-view: day %s (sun x%s game s a real s; was %s)\n",
                     view::format_day_length(next, now_text, sizeof(now_text)),
                     view::format_rate(next, was_text, sizeof(was_text)),
                     view::format_day_length(was, day_was_text, sizeof(day_was_text)));
        return true;
      }
      const f64 was = world.rate;
      const f64 next = view::ladder_step(view::k_world_ladder, was, up);
      if (!world.set_rate(next)) return false;
      (void)follow_world_rate();
      std::fprintf(stderr, "engine-view: world x%s world s a real s (was x%s)%s\n",
                   view::format_rate(next, now_text, sizeof(now_text)),
                   view::format_rate(was, was_text, sizeof(was_text)),
                   time_lapse.active() ? "; the dunes with it" : "");
      return true;
    };
    PendingFrame pending[k_pending_frames];
    u64 folded = view_renderer.stats().folded;
    u64 submissions = 0;
    i64 previous_frame_ns = 0;
    i64 last_title_ns = 0;
    // When the presented frames reached the display (a measured session with present timing): the
    // sample times are kept for the run, and the display times read once, at its end, because
    // reading them blocks for a refresh on this project's driver (gfx::Swapchain::poll_timings).
    // A measured window: an interactive session's or a replay's, or `--windowed --camera-path`'s
    // flight, which draws the path at its own speed in real time — the frame it shows is the path's
    // frame at the wall time since its first, so a slow frame skips path frames instead of slowing
    // the camera, and what the ground's tiles do in it is what a player's clock gets.
    const bool path_in_window = options.windowed && !interactive.on && !window_path.keys.empty();
    const bool keep_records = !options.benchmark.empty() && (interactive.on || path_in_window);
    // `--report` folds the records too, for its long frames, and keeps none (T212).
    const bool window_records =
        keep_records || (g_report.long_frames.enabled() && (interactive.on || path_in_window));
    if (path_in_window && !options.benchmark.empty()) records.reserve(1u << 15);
    i64 path_started_ns = 0;
    const bool timed_display = keep_records && swapchain.present_timing();
    view::DisplayTimes display;
    Vector<u64> record_present_ids;
    if (timed_display) display.reserve(1u << 16);
    if (keep_records) record_present_ids.reserve(1u << 15);
    // `--pace auto` (the default) paces a FIFO-family chain — the modes that show every frame at
    // the display's rate — and leaves mailbox and immediate, which were asked for to run
    // unthrottled, as they are; `display` paces whatever the mode.
    const VkPresentModeKHR mode = swapchain.present_mode();
    const bool fifo_family = mode == VK_PRESENT_MODE_FIFO_KHR ||
                             mode == VK_PRESENT_MODE_FIFO_RELAXED_KHR ||
                             mode == VK_PRESENT_MODE_FIFO_LATEST_READY_KHR;
    const bool pace_wanted = options.pace == "display" || (options.pace == "auto" && fifo_family);
    const bool pace_display = pace_wanted && swapchain.present_wait();
    if (pace_wanted && !pace_display) {
      ENGINE_LOG_WARN(log_view,
                      "the display pacer needs present waits (VK_KHR_present_wait2) on this "
                      "surface; frames are paced by the swapchain's own waits");
    }
    // Longer than any refresh a display runs at (20 Hz), short enough that a window nobody can see
    // still turns over its events.
    constexpr u64 k_pace_timeout_ns = 50'000'000;
    view::DisplayPacer pacer(static_cast<i64>(swapchain.refresh_ns()));
    // The ceiling on a window its display does not pace (`view.present.max_hz`, above).
    const i64 ceiling_hz =
        options.present_max_hz >= 0 ? options.present_max_hz : present_max_hz.get();
    const i64 ceiling_period_ns = ceiling_hz > 0 ? 1'000'000'000 / ceiling_hz : 0;
    if (ceiling_hz == 0 && !pace_display) {
      ENGINE_LOG_WARN(log_view,
                      "no ceiling on this window's presents: a small window its display does not "
                      "pace stops the whole desktop repainting while it lives");
    }
    i64 last_frame_start_ns = 0;
    u64 ceiling_waits = 0;
    bool memory_first_due = false;  // --memory-report's first snapshot, owed between two frames

    bool running = true;
    bool resize_pending = false;
    // What the load saw of the window while it pumped (WindowLoad): a close ends the session now,
    // a resize is acted on by the first frame, and a focus gained takes the pointer as it would.
    if (load.quit) {
      running = false;
      g_report.reason = "closed";
    }
    if (load.resized) resize_pending = true;
    if (load.focus > 0 && live && grab_pointer) pointer_captured = true;
    // The default overlay over the scene's first frames, until the ready milestone.
    view::LoadingOverlay scene_overlay;
    if (options.loading_overlay && !load.game_draws) (void)scene_overlay.create();
    renderer::OverlayDrawData loading_data;
    bool alt_held = false;       // Alt+Enter: Alt's state, from its own key events
    bool chord_enter = false;    // the chord's Enter is down: its repeats and release are ours
    u32 fullscreen_toggles = 0;  // the summary's `presentation.fullscreen_toggles`
    i64 last_shader_poll_ns = 0;
    started_ns = time::monotonic_ns();
    clock_ns = started_ns;
    while (running) {
      // ---- --pace display: sample this frame when the last one reached the display ----------
      // Before the input is polled and the clock read, wait until the frame presented last has
      // been shown (VK_KHR_present_wait2). Each frame then starts one refresh after the one
      // before, from the display's own clock, with at most one frame queued ahead of it; the
      // waits for a frame slot, an image and the present that set the cadence otherwise — and
      // that could fall into two frames per two refreshes — find nothing to wait for
      // (docs/subsystems/apps.md, "Pacing"). Presents that are never shown (a minimized or
      // covered window) cost two timeouts, and then the pacer stops waiting for a while.
      i64 paced_ns = 0;
      u32 paced_depth = 0;
      if (pace_display && pacer.should_wait()) {
        // Depth 1 waits for the last present, depth 2 for the one before it (view::DisplayPacer).
        const u64 last = swapchain.last_present_id();
        paced_depth = pacer.depth();
        const u64 target = last >= paced_depth ? last - (paced_depth - 1) : 0;
        const i64 before_pace = time::monotonic_ns();
        const bool shown = target != 0 && swapchain.wait_for_present(target, k_pace_timeout_ns);
        const i64 after_pace = time::monotonic_ns();
        paced_ns = after_pace - before_pace;
        if (target != 0) pacer.waited(after_pace, shown);
      }
      // ---- the ceiling on a window its display does not pace --------------------------------
      // Mailbox, immediate and `--pace off` leave the cadence to the swapchain's own waits, and a
      // small window has none: it would present thousands of times a second, every one of them
      // through the desktop's compositor. So a frame starts no sooner than a period after the one
      // before it. Yielding rather than sleeping, because the period is a few milliseconds and the
      // system's sleep is coarser than that. Ticks are the session's own and never the frames',
      // so a recording replays to the same trajectory with the ceiling and without.
      // **`--memory-report`'s first snapshot, outside the timed frames** (T168; memory_report.h):
      // every clock that measures a frame or runs the world moves on by what the walk took.
      if (memory_first_due) {
        memory_first_due = false;
        const i64 paused = view::memory_report().take("first_frame", &device, &scene);
        last_frame_start_ns += last_frame_start_ns != 0 ? paused : 0;
        previous_frame_ns += previous_frame_ns != 0 ? paused : 0;
        path_started_ns += path_started_ns != 0 ? paused : 0;
        clock_ns += paused;
        PendingFrame& before = pending[(submissions + k_pending_frames - 1) % k_pending_frames];
        if (submissions > 0 && before.submission == submissions - 1) {
          before.spans.start += paused;
          before.spans.end += before.spans.end != 0 ? paused : 0;
        }
      }
      const i64 before_ceiling = time::monotonic_ns();
      if (ceiling_period_ns > 0 && !pace_display && last_frame_start_ns != 0) {
        const i64 due = last_frame_start_ns + ceiling_period_ns;
        if (before_ceiling < due) {
          ++ceiling_waits;
          while (time::monotonic_ns() < due)
            std::this_thread::yield();
        }
      }
      const i64 frame_start = time::monotonic_ns();
      // `--report`'s frame times: the last frame's own, start to start (no-op unasked).
      if (last_frame_start_ns != 0)
        g_report.frames.add(static_cast<f64>(frame_start - last_frame_start_ns) / 1.0e6);
#if ENGINE_VIEW_GAME
      if (g_game != nullptr && last_frame_start_ns != 0)
        g_game->note_render_frame(static_cast<f64>(frame_start - last_frame_start_ns) / 1.0e6);
#endif
      last_frame_start_ns = frame_start;
      // The last frame's interval ends here (FrameRecord's `sections`): its tail is the time from
      // its present to this start, and the pacer's and the ceiling's waits above are its `pace_ms`.
      const i64 start_cpu =
          window_records
              ? frame_started(pending, submissions, frame_start,
                              static_cast<f64>(paced_ns + frame_start - before_ceiling) / 1.0e6)
              : 0;
      view::loop_at(rendered, session.tick().value);  // T216: where a fault finds the loop
      // --inject-input: the log's keys and motion go onto the window's own queue as their ticks
      // come due, and come back out of poll() below like anything the platform delivered.
      const std::span<const input::RawEvent> injected = interactive.injected.events();
      while (inject_cursor < injected.size() && injected[inject_cursor].tick <= session.next()) {
        window::Event synthetic;
        if (view::window_event_of(injected[inject_cursor], synthetic)) {
          (void)window.push_event(synthetic);
        }
        ++inject_cursor;
      }
      // The record's `world` (W82): the loop's time outside `begin_frame`, the waits and
      // `submit_frame`, by what it did; the window's input first.
      scene::FrameWorld world_parts;
      window::Event event;
      while (window.poll(event)) {
        // ---- Alt+Enter: the window's, not the game's -----------------------------------------
        // The event carries no modifier bits, so Alt is followed from its own key events (and
        // forgotten when the window loses focus, whose Alt-up goes to someone else). The chord's
        // Enter — its press, its repeats, and the release that ends them, whenever Alt was let
        // go — is consumed here: it reaches neither the result panel nor the edge below, so the
        // session's input, its recording and the game never see a press of Enter from it. Alt's
        // own events pass on as they always did. An injected run takes no chord from its log:
        // its window's size is the run's.
        if (event.kind == window::EventKind::KeyDown || event.kind == window::EventKind::KeyUp) {
          if (event.key == window::Key::Alt) {
            alt_held = event.kind == window::EventKind::KeyDown;
          } else if (event.key == window::Key::Enter) {
            if (event.kind == window::EventKind::KeyDown && alt_held && !event.repeat &&
                !chord_enter && options.inject_input.empty()) {
              chord_enter = true;
              if (window.set_fullscreen(!window.fullscreen())) {
                ++fullscreen_toggles;
                ENGINE_LOG_INFO(log_view, "window toggled",
                                log::field("fullscreen", window.fullscreen()));
              }
              continue;
            }
            if (chord_enter) {
              if (event.kind == window::EventKind::KeyUp) chord_enter = false;
              continue;
            }
          }
        }
        if (event.kind == window::EventKind::FocusLost) alt_held = false;
        switch (event.kind) {
          case window::EventKind::Quit:
          case window::EventKind::CloseRequested:
            running = false;
            g_report.reason = "closed";
            break;
          case window::EventKind::Resized:
            resize_pending = true;
            set_hud_display_scale(window.display_scale());
            break;
          case window::EventKind::ScaleChanged:
            set_hud_display_scale(event.value > 0.0f ? event.value : window.display_scale());
            break;
          case window::EventKind::KeyDown:
            // In an interactive session Escape is an action (`capture`), read at its tick below:
            // it gives the pointer back, or with the pointer already free ends the session.
            if (!interactive.on && event.key == window::Key::Escape) {
              running = false;
              g_report.reason = "escape";
            } else if (end_panel && game_over() && !game_failed()) {
              // The result panel's keys, read from the window and not the session's map: the run
              // is over and nothing of the game is bound. Enter and Escape end the session (the
              // report's reason is `end_run`, finish_game's); R starts a new run.
              if (event.key == window::Key::Enter || event.key == window::Key::Escape) {
                exit_requested = true;
              } else if (event.key == window::Key::R) {
                game_new_run();
              }
            }
            break;
          case window::EventKind::FocusGained:
            // Switching to the window is switching to fly it: it takes the pointer. Not in an
            // injected run, whose capture follows its log and not the desktop.
            if (live && grab_pointer && !pointer_captured) {
              pointer_captured = true;
              title_dirty = true;
            }
            break;
          case window::EventKind::FocusLost:
            // Whoever switched away gets the pointer back; coming back takes it again.
            if (live && grab_pointer && pointer_captured) {
              pointer_captured = false;
              title_dirty = true;
            }
            break;
          case window::EventKind::MouseButtonDown:
            // A click in the window takes the pointer — the log's click too, in an injected run.
            // The click is converted below like any button; nothing is bound to one.
            if (live && !pointer_captured) {
              pointer_captured = true;
              title_dirty = true;
            }
            break;
          default: break;
        }
        // The one conversion (window_input.h): stamped with the tick it will be fed at. Motion
        // the platform reported before relative mode came on is dropped (`PointerGate`).
        pointer_gate.captured = pointer_captured;
        if (live) edge.add(event, session.next(), pointer_gate.looking(event));
      }
      world_parts.input_ms = static_cast<f64>(time::monotonic_ns() - frame_start) / 1.0e6;
      if (!running) break;

      // Hot reload: recompile edited shaders four times a second and rebuild every pipeline.
      if (time::monotonic_ns() - last_shader_poll_ns > 250'000'000) {
        last_shader_poll_ns = time::monotonic_ns();
        Vector<std::string> changed;
        std::string reload_error;
        const bool ok = view_renderer.poll_shaders(changed, &reload_error);
        if (!reload_error.empty()) {
          std::fprintf(stderr, "engine-view: shader compile error:\n%s\n", reload_error.c_str());
        }
        if (!ok) {
          exit_code = fail("pipelines", reload_error);
          break;
        }
        for (const std::string& name : changed) {
          ENGINE_LOG_INFO(log_view, "pipelines rebuilt after shader reload",
                          log::field("shader", name));
        }
      }
      if (resize_pending) {
        resize_pending = false;
        if (!swapchain.resize(window.pixel_width(), window.pixel_height(), &error)) {
          exit_code = fail("resize", error);
          break;
        }
        if (window.pixel_width() > 0 && window.pixel_height() > 0 &&
            !view_renderer.resize(swapchain.extent().width, swapchain.extent().height, &error)) {
          exit_code = fail("targets", error);
          break;
        }
      }

#if ENGINE_VIEW_WORLD
      // The streamed world from the last frame's camera, before this frame begins (the first
      // fills the ring round the camera: `ViewWorld::window_mode`).
      const view::ViewWorld::Counters world_then = view_world.counters();
      const bool settled = !options.capture.empty() || !options.marker_captures.empty();
      if (view_world.valid() && world_camera_set &&
          !view_world.update(world_camera, rendered,
                             view::ViewWorld::window_mode(rendered, settled), 0,
                             static_cast<u32>(rendered), true, &error)) {
        exit_code = fail("world", error);
        break;
      }
      world_parts.update_ms =
          view_world.valid() && world_camera_set ? view_world.last_update_ms() : 0.0;
      view_world.add_parts(world_then, world_parts);
#else
      const i64 world_started = time::monotonic_ns();
      ground.follow_tiles(terrain_camera.position);
      world_parts.ground_ms = static_cast<f64>(time::monotonic_ns() - world_started) / 1.0e6;
#endif
      // The game's props, on a frame a prop changed (game_props.h): between frames, after the
      // world's own update so the two go over as one tail where there is a world.
      const i64 props_started = time::monotonic_ns();
#if ENGINE_VIEW_WORLD
      if (!hand_over_game_props(&view_world, view_renderer, &error)) {
#else
      if (!hand_over_game_props<void>(nullptr, view_renderer, &error)) {
#endif
        exit_code = fail("game", error);
        break;
      }
      // The CPU's share of the frame is everything but the waits: for a free frame slot (the GPU),
      // for a swapchain image and in the present (the display), and the pacer's own. Each is
      // timed on its own, because which of them a frame's time went to is the whole question
      // presentation pacing asks (docs/subsystems/apps.md, "Pacing").
      // The rings follow the last frame's camera, as the streamed world does.
      const i64 ground_started = time::monotonic_ns();
      world_parts.props_ms = static_cast<f64>(ground_started - props_started) / 1.0e6;
      time_lapse.frame(1.0 / view::k_frame_index_hz, terrain_camera.position);
      const i64 before_waits = time::monotonic_ns();
      world_parts.ground_ms += static_cast<f64>(before_waits - ground_started) / 1.0e6;
      view_renderer.begin_frame();
      const i64 slot_free = time::monotonic_ns();
      if (window_records) {
        take_folded(view_renderer, folded, pending, records, &record_present_ids,
                    &g_report.long_frames, keep_records);
      }
      u32 image_index = 0;
      const i64 before_acquire = time::monotonic_ns();
      const gfx::PresentStatus acquired =
          swapchain.acquire(view_renderer.acquire_semaphore(), image_index);
      if (acquired != gfx::PresentStatus::Ok) {
        view_renderer.abort_frame();
        if (acquired == gfx::PresentStatus::Error) {
          exit_code = fail("acquire", swapchain.last_error());
          break;
        }
        resize_pending = true;  // minimized or out of date: try again next loop
        continue;
      }
      const i64 after_waits = time::monotonic_ns();
      extent_width = view_renderer.width();
      extent_height = view_renderer.height();

      renderer::FrameDesc frame;
      u32 ticks_this_frame = 0;
      bool session_done = false;
      i64 sampled_ns = 0;    // when the frame read the clock: what its display latency is from
      view::FlyState drawn;  // the camera the frame draws, and the simulated time it stands for
      f64 drawn_time = 0.0;
      if (interactive.on) {
        // ---- the ticks due by now, as late as possible before the frame is recorded -----------
        const i64 now = time::monotonic_ns();
        sampled_ns = now;
        clock.advance(now - clock_ns);
        clock_ns = now;
        while (clock.step()) {
        }
        u64 to = clock.tick().value;
        if (session_end != 0 && to > session_end) to = session_end;
        // **An injected run stops short of the next event it has not handed the window yet**
        // (docs/subsystems/apps.md, "Driving a window with nobody at it"). An event goes onto the
        // queue when its tick is the next to run (above) and is fed at the next tick the frame
        // runs, so a frame that ran several ticks — a slow one, on a loaded machine — ran past the
        // events whose ticks fell inside it: they went on the next frame's queue and landed late,
        // and the ones inside the session's last frame were never fed at all (the test fixture's
        // last marker, pressed at tick 475 of 480). Held here, every event lands on its own tick
        // at any frame rate, and the frames after catch the session up with the clock. Somebody at
        // the window is never held: their events are polled as they come.
        if (inject_cursor < injected.size()) {
          const u64 hold = injected[inject_cursor].tick.value;
          if (hold > 0 && to >= hold) to = hold - 1;
        }
        const u64 before = session.tick().value;
        // The ground as this frame draws it, for the walker's ticks (the time-lapse moved it
        // above).
        walker.set_drawn(drawn_ground(time_lapse, scene_data));
        poll_game();  // a rebuilt game module, between the last frame's ticks and this one's
        walk_probe.begin(time_lapse.recentre_stage());
        const i64 ticks_started = time::monotonic_ns();
        const i64 game_before = game_tick_ns(), sound_before = game_sound_ns();
        if (interactive.replay) {
          replay_cursor = session.run(interactive.log.events(), replay_cursor, SimTick{to});
        } else {
          // A module held for its milestone (ABI 7) has not handed the player control yet: the
          // walker stands, and what was pressed meanwhile reaches neither it nor the recording.
          if (game_held()) edge.clear();
          (void)session.run(edge.events(), 0, SimTick{to});
          if (session.tick().value > before) {
            // Fed, so recorded: what the log holds is exactly what the camera was flown with.
            // Events still waiting for a tick are neither, and a session that ends with some
            // waiting drops them from both.
            if (!options.record_input.empty()) {
              for (const input::RawEvent& e : edge.events())
                recording.record(e);
            }
            edge.clear();
          }
          // T216: on disk every half second, and on the tick a mark is made.
          view::journal_step(journal, recording, view::lost_records(), session.tick().value,
                             session.trajectory().markers.size());
          walked = walk_probe.end();
          while (capture_seen != session.capture_presses()) {
            ++capture_seen;
            // Escape, at the tick it was pressed on: with the pointer held, give it back (the
            // camera stops turning with the mouse; the keys still fly it); with it already free,
            // end the session — this frame is drawn and presented, and the run ends as a closed
            // window's does, the summary and the recording written.
            if (pointer_captured) {
              pointer_captured = false;
              title_dirty = true;
            } else {
              exit_requested = true;
            }
          }
          if (grab_pointer && pointer_grabbed != pointer_captured) {
            const bool taken = window.set_relative_mouse(pointer_captured);
            pointer_grabbed = pointer_captured;
            // A platform that refuses the mode leaves the absolute pointer looking, as before.
            pointer_gate.takes_pointer = !pointer_captured || taken;
          }
          // What the next frame's motion is judged by: the mode as SDL has it, and since when.
          pointer_gate.relative = window.relative_mouse();
          pointer_gate.relative_since_ns = window.relative_mouse_since_ns();
        }
        world_parts.ticks_ms = static_cast<f64>(time::monotonic_ns() - ticks_started) / 1.0e6;
        world_parts.game_ms = static_cast<f64>(game_tick_ns() - game_before) / 1.0e6;
        world_parts.sound_ms = static_cast<f64>(game_sound_ns() - sound_before) / 1.0e6;
        ticks_this_frame = static_cast<u32>(session.tick().value - before);
        // The time-lapse keys at the ticks they were pressed on — live, and in a replay in the
        // window, which presses them where its recording did (an offscreen replay never reaches
        // here: its rates are the flags').
        for (u32 c = 0; c < view::k_view_controls; ++c) {
          const auto control = static_cast<view::ViewControl>(c);
          while (control_seen[c] != session.control_presses(control)) {
            ++control_seen[c];
            if (view::wind_control(control)) {
              // W151: the session stepped the wind at the tick; this says where it stands.
              char said[64];
              std::fprintf(stderr, "engine-view: %s\n",
                           view::format_wind(session.wind(), said, sizeof(said)));
              title_dirty = true;
            } else if (step_rate(control)) {
              title_dirty = true;
            }
          }
        }  // The walk mode's switch, once however many ticks it took: a line on the console and the
        // title at once.
        if (camera_seen != session.camera_toggles()) {
          camera_seen = session.camera_toggles();
          title_dirty = true;
          std::fprintf(stderr, "engine-view: %s person\n",
                       session.third_person() ? "third" : "first");
        }
        if (modes_seen != session.mode_changes()) {
          modes_seen = session.mode_changes();
          title_dirty = true;
          if (session.walking()) {
            std::fprintf(stderr, "engine-view: walking (%s%s%s)\n", walker.collision(),
                         walker.why().empty() ? "" : ": ", walker.why().c_str());
          } else {
            std::fprintf(stderr, "engine-view: flying\n");
          }
        }
        // The sky's day and the world move by the frame's simulated seconds — its ticks — at the
        // rates now; a game's frame takes the runner's clocks, stepped by those same ticks at the
        // rates each had, and the dunes follow a world rate its keys changed.
        sun.advance(static_cast<f64>(ticks_this_frame) / static_cast<f64>(session_hz));
        world.advance(static_cast<f64>(ticks_this_frame) / static_cast<f64>(session_hz));
        if (game_clock(sun, world)) (void)follow_world_rate();
        session_done = session_end != 0 && session.tick().value >= session_end;
        // **The camera between the last two ticks**, at the fraction of a tick the clock holds
        // past the last one it ran: a frame's camera then moves by the frame's own time, where
        // one sampled at the last tick boundary moved by whole ticks — 3, 3, 3, 2 at 240 Hz on an
        // 82 Hz display — and a near object under a turning, strafing camera stuttered at that
        // beat (docs/experiments/first-interactive-session-2026-09-24.md). One tick behind, so it
        // is interpolated and never predicted. The ticks themselves are untouched: this reads the
        // session's state, the trajectory is still the ticks', and a replay, a marker capture and
        // an offscreen frame all stay tick-aligned. A session that has reached its end, or a
        // clock that ran ahead of it, draws the last tick.
        const f32 alpha =
            session.tick().value == clock.tick().value ? clock.interpolation_alpha() : 1.0f;
        frame.camera = session.camera_at(alpha);
        // With a body worn, the eye at its face, from the same interpolated look (P58; player.h).
        frame.camera = player_camera(
            session, view::fly_interpolate(session.previous(), session.state(), alpha),
            frame.camera, session.third_person());
        frame.frame_index = session.frame_index();
        view::set_frame_walker(walker, session.walking(), frame.flora);  // the trees' push
#if ENGINE_VIEW_WALK_PHYSICS
        if (collision_draw.draw
                .valid()) {  // P62: the walker's capsule, and its ring round the feet
          scene_collision::DrawCapsule capsule{walker.feet(), walker.params().radius,
                                               walker.params().height};
          collision_draw.draw.set_capsule(session.walking() ? &capsule : nullptr);
        }
#endif
        // What the frame draws, for the frame log: the pose and the simulated time it stands for.
        drawn = view::fly_interpolate(session.previous(), session.state(), alpha);
        const u64 last_tick = session.tick().value;
        drawn_time = last_tick > 0 ? (static_cast<f64>(last_tick - 1) + static_cast<f64>(alpha)) /
                                         static_cast<f64>(session_hz)
                                   : 0.0;
      } else {
        const u32 path_frames = options.frames != 0 ? options.frames : window_path.frame_count();
        u32 path_frame = static_cast<u32>(rendered);
        if (path_in_window) {
          // The path's own speed in real time (`--windowed`): the frame its clock has reached
          // since the first frame began, and the run ends on its last frame.
          if (path_started_ns == 0) path_started_ns = frame_start;
          const f64 at = static_cast<f64>(frame_start - path_started_ns) / 1.0e9 *
                         static_cast<f64>(window_path.fps);
          path_frame = static_cast<u32>(std::min(
              std::floor(at + 0.5), static_cast<f64>(path_frames > 0 ? path_frames - 1 : 0)));
          session_done = path_frame + 1 >= path_frames;
          drawn_time = renderer::camera_path_frame_time(window_path, path_frame, path_frames);
        }
        frame.camera = !window_path.keys.empty()
                           ? renderer::camera_path_frame(window_path, path_frame, path_frames)
                       : options.fly_frames > 0
                           ? renderer::fly_camera(scene_data.center, scene_data.radius,
                                                  options.fly_from, options.fly_to,
                                                  static_cast<u32>(rendered), options.fly_frames)
                           : renderer::orbit_camera(scene_data.center, scene_data.radius,
                                                    options.orbit, rendered);
        frame.frame_index = rendered;
        // As offscreen: a sixtieth of a second a frame, so frame f is lit as `--frames` lights it.
        sun.time_s =
            sun.rate * static_cast<f64>(rendered) / static_cast<f64>(view::k_frame_index_hz);
        world.time_s =
            world.rate * static_cast<f64>(rendered) / static_cast<f64>(view::k_frame_index_hz);
      }
      frame.sky_time_s = sky_offset + sun.time_s;
      frame.world_time_s = world.time_s;
      frame.wind = session.wind().live();  // W151: the keys' and the game's wind
      // What the frames say about readiness, fed past the ready rung to the last milestone (T211).
      startup.feed([&]() {
        view::Readiness r;
        r.frame_done = rendered > 0;
        r.controllable = !walker.available() || walker.stats().ticks > 0;
        r.collision = !walker.available() || walker.ground_ready();
        r.world_settled = true;
#if ENGINE_VIEW_WORLD
        if (view_world.valid()) {
          const world::UpdateStats& last = view_world.world().last();
          r.world_settled = last.activated == 0 && last.changed == 0 &&
                            last.deferred_promotions == 0 && last.deferred_demotions == 0;
        }
#endif
        r.pages_settled = view_renderer.stats().stream.pending == 0 &&
                          view_renderer.stats().stream.loads_in_flight == 0;
        const auto g = renderer::frame_terrain(time_lapse);
        r.ground_settled = !g.has_value() || (g->chunks_built == 0 && g->layout_lag_m == 0.0);
        return r;
      });
      // **Until the ready rung** (apps.md, "The loading presentation"): the hand-over and the
      // overlay, the module's HUD when it draws its loading screen or the default line and bar.
      if (!load_ready) {
        memory_first_due = rendered > 0 && view::memory_report().on();  // taken between frames
        if (load_controllable_ns == 0 && startup.reached("player_controllable"))
          load_controllable_ns = time::monotonic_ns();
        if (startup.reached(view::k_startup_milestones[load_ready_rung])) {
          load_ready = true;
          load_ready_ns = time::monotonic_ns();
          game_release();
          profiling::progress_finish();
          profiling::ProgressPlan measured;
          profiling::progress_measured(measured);
          std::string why;
          if (!load_plan_path.empty() && !view::save_progress_plan(load_plan_path, measured, &why))
            ENGINE_LOG_INFO(log_view, "the load's plan was not kept", log::field("reason", why));
          if (load.game_draws) game_loading_call(true);
          profiling::progress_stop();
        } else if (load.game_draws) {
          game_loading_call(false);
        }
      }
      frame.overlay = game_hud_overlay(view_renderer);  // the game's HUD, when it has one
      if (!load_ready && !load.game_draws && scene_overlay.valid() && frame.overlay == nullptr) {
        profiling::LoadProgress p;
        profiling::progress_read(p);
        view::RendererTextures textures(view_renderer);
        std::string why;
        if (scene_overlay.build(p, view_renderer.width(), view_renderer.height(),
                                g_hud_display_scale, textures, loading_data, why) &&
            !loading_data.commands.empty()) {
          frame.overlay = &loading_data;
        }
      }
      frame.exposure = exposure_keys;
      terrain_camera = frame.camera;  // the next frame's rings follow this one
#if ENGINE_VIEW_WORLD
      world_camera = frame.camera;  // the next frame's world follows this one
      world_camera_set = true;
#endif
#if ENGINE_VIEW_ANIMATION
      // **The clock** (animation.h). In a session the world was brought up to the session's tick
      // by the tick observer while the ticks above ran, each step's tiers decided from its tick's
      // camera, so a frame only takes the matrices as they stand. Without one it is the frame
      // index: the camera first, then the step — `update_animation_lod` reads **this** frame's
      // frusta, and the step ticks the world with the divisors that decision left — one fixed step
      // per frame, so `--frames N` advances exactly N steps and two runs produce the same picture
      // whatever the machine was doing.
      if (animated) {
        if (!interactive.on) {
          (void)view::advance_animation(*animated, view_renderer, frame.camera, "frames",
                                        view::k_frame_index_hz, rendered + 1);
        }
        // The whole contract: one span, and one run per instance.
        view::set_frame_joints(*animated, frame);
      }
      // `--morph-animate`: the pose stage's weights, sampled from the clip's weight tracks on
      // exactly the same plain-span contract the joint matrices travel on. The clip writes only
      // the channels its tracks name, so the array is filled with the mesh's *default* weights
      // first — a channel nothing animates then plays at what the asset said rather than at zero.
      if (!morph_pose_weights.empty()) {
        const f32 seconds = static_cast<f32>(frame.frame_index) / 60.0f * options.anim_speed;
        for (u32 c = 0; c < morph_pose_weights.size(); ++c)
          morph_pose_weights[c] = morph_defaults[c];
        if (morph_clip != nullptr) {
          morph_clip->sample_weights(
              seconds, std::span<f32>(morph_pose_weights.data(), morph_pose_weights.size()));
        }
        frame.morph_weights = {morph_pose_weights.data(), morph_pose_weights.size()};
      }
#endif
      view::live_water_frame(interactive.on ? 0 : rendered + 1, world.rate);  // W191: arm the ticks
      frame.set_color(swapchain.image(image_index), swapchain.view(image_index));
      frame.final_layout = gfx::ImageLayout::Present;
      frame.wait = view_renderer.acquire_semaphore();
      frame.signal = swapchain.render_finished(image_index);
      const i64 before_submit = time::monotonic_ns();
      const u64 value = view_renderer.submit_frame(frame, &error);
      if (value == 0) {
        exit_code = fail("frame", error);
        break;
      }
      if (interactive.on || path_in_window) {
        // ---- pacing: what the title says, and what a --benchmark record carries --------------
        const i64 submitted_ns = time::monotonic_ns();
        const std::optional<scene::FrameWind> wind_now = frame_wind(session, view_renderer);
        const f64 frame_ms = previous_frame_ns != 0
                                 ? static_cast<f64>(frame_start - previous_frame_ns) / 1.0e6
                                 : 0.0;
        previous_frame_ns = frame_start;
        if (frame_ms > 0.0) pacing.add(frame_start, static_cast<f32>(frame_ms));
        if (window_records) {
          PendingFrame& p = pending[submissions % k_pending_frames];
          p.submission = submissions;
          p.frame = static_cast<u32>(rendered);
          // Only a kept record carries the time-lapse; its levels allocate (T212, `--report`).
          if (keep_records) p.terrain = renderer::frame_terrain(time_lapse);
          p.wind = wind_now;
          p.walk.reset();
          if (walker.available()) p.walk = walked;
          p.ticks = ticks_this_frame;
          // A session's simulated time, or the path time a windowed flight drew.
          p.time = path_in_window
                       ? drawn_time
                       : static_cast<f64>(session.tick().value) / static_cast<f64>(session_hz);
          p.cpu_ms = static_cast<f64>((before_waits - frame_start) + (before_acquire - slot_free) +
                                      (submitted_ns - after_waits)) /
                     1.0e6;
          p.frame_ms = frame_ms;
          p.wait_ms = static_cast<f64>(slot_free - before_waits) / 1.0e6;
          p.acquire_ms = static_cast<f64>(after_waits - before_acquire) / 1.0e6;
          p.pace_ms = static_cast<f64>(paced_ns) / 1.0e6;
          p.pace_depth = paced_depth;
          p.submit_ms = static_cast<f64>(submitted_ns - before_submit) / 1.0e6;
          // The world section: the CPU's share less the renderer's submission, by its parts.
          world_parts.total_ms =
              static_cast<f64>((before_waits - frame_start) + (before_acquire - slot_free) +
                               (before_submit - after_waits)) /
              1.0e6;
          world_parts.other_ms =
              world_parts.total_ms -
              (world_parts.update_ms + world_parts.ground_ms + world_parts.props_ms +
               world_parts.ticks_ms + world_parts.input_ms);
          p.world = world_parts;
          // The loop's spans, in its order (renderer::FrameSpans); the present's below.
          p.spans = renderer::FrameSpans{};
          p.spans.start = frame_start;
          p.start_cpu = start_cpu;
          p.next_cpu = 0;
          p.spans.host_ms = static_cast<f64>(before_waits - frame_start) / 1.0e6;
          p.spans.begin_call_ms = static_cast<f64>(slot_free - before_waits) / 1.0e6;
          p.spans.fold_ms = static_cast<f64>(before_acquire - slot_free) / 1.0e6;
          p.spans.acquire_ms = p.acquire_ms;
          p.spans.ticks_ms = static_cast<f64>(before_submit - after_waits) / 1.0e6;
          p.spans.submit_ms = p.submit_ms;
          p.spans.end = submitted_ns;
          p.present_ms = 0.0;  // after the present, below
          p.present_id = 0;
          p.pose = drawn;
          p.pose_time = drawn_time;
        }
        // **The title**: the two rates and the pointer first, at once when one changes, then the
        // frame's numbers, four times a second — a title rewritten every frame is unreadable, and
        // setting one is a round trip to the window system, so it is set only when its text moved.
        if (title_dirty || frame_start - last_title_ns >= 250'000'000) {
          title_dirty = false;
          last_title_ns = frame_start;
          view::TitleStatus status;
          status.mode = !session.walking() ? view::TitleMode::flying
                        : std::strcmp(walker.collision(), "physics") == 0
                            ? view::TitleMode::walking
                            : view::TitleMode::walking_ground;
          status.third_person = session.walking() && session.third_person();
          // The sky's hour as the last frame drew it, the day's length and the world's rate.
          status.has_hour = view_renderer.stats().sky.active;
          status.hour = static_cast<f64>(view_renderer.stats().sky.hour);
          status.sun_rate = sun.rate;
          status.world_rate = world.rate;
          status.live = !interactive.replay;
          status.captured = pointer_captured;
          char wind_text[64];  // W151: the live wind beside the day and the world
          if (session.wind().set_now())
            status.wind = view::format_wind(session.wind(), wind_text, sizeof(wind_text));
          char status_text[224];
          (void)view::format_status(status, status_text, sizeof(status_text));
          constexpr const char* k_dash = " \xE2\x80\x94 ";  // U+2014 EM DASH, in UTF-8
          char title[512];  // the status's 224 and the frame's numbers: GCC's -Wformat-truncation
          const f32 p99 = pacing.percentile(frame_start, 1'000'000'000, 0.99);
          if (interactive.replay) {
            std::snprintf(title, sizeof(title),
                          "engine-view%s%s%sreplay tick %llu of %llu%s%.2f ms, p99 %.2f ms (1 s)",
                          k_dash, status_text, k_dash,
                          static_cast<unsigned long long>(session.tick().value),
                          static_cast<unsigned long long>(session_end), k_dash,
                          static_cast<f64>(pacing.last_ms()), static_cast<f64>(p99));
          } else {
            std::snprintf(title, sizeof(title),
                          "engine-view%s%s%s%.2f ms, p99 %.2f ms (1 s)%stick %llu%s", k_dash,
                          status_text, k_dash, static_cast<f64>(pacing.last_ms()),
                          static_cast<f64>(p99), k_dash,
                          static_cast<unsigned long long>(session.tick().value),
                          options.record_input.empty() ? "" : ", recording");
          }
          if (std::strcmp(title, shown_title) != 0) {
            window.set_title(title);
            std::snprintf(shown_title, sizeof(shown_title), "%s", title);
          }
        }
      }
      ++submissions;
      ++rendered;

      // A windowed path flight ends on the path's last frame by its own clock, not on a count.
      // A game that ended the run (end_run, or an export that failed) ends it after this frame —
      // unless this is a live window on the result panel (`end_panel`), which stays until Enter,
      // Escape or the window's close, or R starts a new run; a failure ends it either way.
      const bool stays = end_panel && game_over() && !game_failed();
      if (stays && !end_announced) {
        end_announced = true;
        std::fprintf(
            stderr, "engine-view: game: the run is over; Enter or Esc quits, R starts a new run\n");
      }
      const bool last = (options.frames != 0 && rendered >= options.frames && !path_in_window) ||
                        session_done || (game_over() && !stays);
      if (last && !options.capture.empty()) {
        view_renderer.wait(value);
        view_renderer.collect_visible();
        gfx::Capture shot;
        renderer::CapturedFrame picture;
        // A 10-bit window's picture reaches the 8-bit PNG through the output encode's own noise at
        // 8 bits when the frame dithers (gfx/capture.h), so the PNG carries no bands the window
        // did not; rounded plainly when it does not. Its light, the EXR (`--capture x.exr`, or
        // `light` in --capture-channels), is decoded from the presented image's own codes: an HDR
        // window's PQ codes or half floats, or an SDR one's 8 or 10 bits (renderer/capture.h).
        const renderer::CaptureChannels& want = options.capture_channels;
        if (!gfx::capture_image(device, swapchain.image(image_index), gfx::ImageLayout::Present,
                                shot, &error) ||
            (want.color &&
             !gfx::capture_to_rgba8(shot, picture.color, true, resolved.settings.dither)) ||
            (want.light &&
             !renderer::capture_light(shot, view_renderer.display(),
                                      renderer::display_levels(resolved.settings).paper_white_nits,
                                      picture, &error))) {
          exit_code = fail("capture", error.empty() ? "unsupported swapchain format" : error);
        } else {
          picture.width = shot.width;
          picture.height = shot.height;
          if (!write_shot(options.capture, picture, error)) {
            exit_code = fail("capture", error);
          } else {
            captured = true;
            window_capture_levels = capture_levels(shot);  // at the image's own depth
          }
        }
      }
      const i64 before_present = time::monotonic_ns();
      const gfx::PresentStatus presented =
          swapchain.present(image_index, swapchain.render_finished(image_index));
      const i64 after_present = time::monotonic_ns();
      if (window_records) {
        PendingFrame& p = pending[(submissions - 1) % k_pending_frames];
        p.present_ms = static_cast<f64>(after_present - before_present) / 1.0e6;
        // What followed the submission before the present — the title, a last frame's capture —
        // and the present itself; the tail runs from here to the next start.
        if (p.spans.end != 0) {
          p.spans.after_ms = static_cast<f64>(before_present - p.spans.end) / 1.0e6;
          p.spans.present_ms = p.present_ms;
          p.spans.end = after_present;
        }
        p.present_id = swapchain.last_present_id();
        if (timed_display) display.sampled(p.present_id, sampled_ns);
      }
      if (presented == gfx::PresentStatus::Error) {
        exit_code = fail("present", swapchain.last_error());
        break;
      }
      if (presented == gfx::PresentStatus::OutOfDate) resize_pending = true;
      if (last || exit_code != 0 || exit_requested) {
        running = false;
        if (g_report.reason.empty()) {
          g_report.reason = exit_code != 0   ? "error"
                            : exit_requested ? "escape"
                            : session_done   ? (path_in_window ? "path" : "session")
                                             : "frames";
        }
      }
    }
    finished_ns = time::monotonic_ns();
    if (interactive.on) report_walk(session);
    finish_game();
    if (window_records && view_renderer.valid() && exit_code == 0) {
      // The last frames' GPU numbers fold in when their slots come around again: bring those
      // around with nothing drawn and nothing presented, and the session's last frames have
      // records too.
      for (u32 d = 0; d < options.frames_in_flight; ++d) {
        view_renderer.begin_frame();
        take_folded(view_renderer, folded, pending, records, &record_present_ids,
                    &g_report.long_frames, keep_records);
        view_renderer.abort_frame();
      }
    }
    if (view_renderer.valid()) view_renderer.wait_idle();
    view_renderer.sample_gpu_memory();
    if (grab_pointer && pointer_grabbed) (void)window.set_relative_mouse(false);
    if (interactive.on && exit_code == 0) {
      interactive_text = write_json(interactive_summary(interactive, session, options),
                                    JsonWriteOptions{.pretty = false});
      journal.file.close();  // T216: the whole log replaces the journal, and says what it cost
      if (journal.appends > 0) std::fprintf(stderr, "%s\n", view::journal_summary(journal).c_str());
      if (!options.record_input.empty() &&
          !save_recording(options, interactive, session, recording, error)) {
        exit_code = fail("record-input", error);
      }
    }
    if (view_renderer.valid()) {
      views_text = write_json(views_summary(view_renderer.views(), view_renderer.stats()),
                              JsonWriteOptions{.pretty = false});
      streaming_text = write_json(streaming_summary(view_renderer.streamer().stats()),
                                  JsonWriteOptions{.pretty = false});
    }
    time_lapse.finish();
    if (time_lapse.active()) {
      time_lapse_text =
          write_json(renderer::time_lapse_summary(time_lapse, view_renderer.stats(), scene),
                     JsonWriteOptions{.pretty = false});
    }
    sun_text = write_json(
        renderer::sun_summary(resolved.settings, day_state(sun, world), view_renderer.stats()),
        JsonWriteOptions{.pretty = false});
    medium_text = write_json(medium_summary(medium, view_renderer.stats()),  // brief-volumetrics
                             JsonWriteOptions{.pretty = false});
#if ENGINE_VIEW_ANIMATION
    if (animated)
      anim_text =
          write_json(view::anim_summary(*animated, rendered), JsonWriteOptions{.pretty = false});
#endif
    machine_end = bench::sample_machine_state(bench::k_sample_window_ms);
    // The run's display times, read now that the quarter-second machine sample above has given
    // the last presents time to reach the display, and written into every record.
    if (timed_display) {
      Vector<gfx::PresentTiming> timings(1024);
      for (u32 n = swapchain.poll_timings(timings.data(), timings.size()); n > 0;
           n = swapchain.poll_timings(timings.data(), timings.size())) {
        for (u32 t = 0; t < n; ++t)
          display.shown(timings[t].id, timings[t].shown_ns);
      }
      fill_display_times(display,
                         std::span<const u64>(record_present_ids.data(), record_present_ids.size()),
                         std::span<scene::FrameRecord>(records.data(), records.size()));
    }

    // ---- an interactive session's --benchmark: the flythrough's JSONL, frame by frame ---------
    // One record per frame the window presented (the GPU's passes, the CPU's milliseconds, the
    // frame time, the ticks it consumed, visible pairs, streaming), then the same summary line a
    // flythrough ends with, so tools/flythrough.ps1's readers read a session without a new case.
    if (keep_records && exit_code == 0) {
      scene::FlythroughSummary summary;
      summary.format = "engine.flythrough.v1";
      describe_run(scene_data, options,
                   interactive.replay ? options.replay_input
                   : path_in_window   ? options.camera_path
                                      : std::string("interactive"),
                   interactive.replay ? interactive.log_hash : 0, resolved, view_renderer, scene,
                   summary);
      summary.device = device.adapter().name;
      const u32 frames = static_cast<u32>(rendered);
      renderer::summarize_frames(
          std::span<const scene::FrameRecord>(records.data(), records.size()), frames, 1,
          renderer::CameraPath{}, summary);
      summary.frames = frames;
      summary.repeats = 1;
      summary.seconds = static_cast<f64>(finished_ns - started_ns) / 1.0e9;
      summary.wall_ms_per_frame = frames > 0 ? summary.seconds * 1000.0 / frames : 0.0;
      summary.gpu_memory_used_mib = view_renderer.stats().gpu_memory.used_mib;
      summary.gpu_memory_budget_mib = view_renderer.stats().gpu_memory.budget_mib;
      JsonValue machine = JsonValue::object();
      machine.set("start", bench::machine_state_json(machine_start));
      machine.set("end", bench::machine_state_json(machine_end));
      summary.machine_state = std::move(machine);
      summary.quiet =
          bench::is_quiet(bench::worst_of(machine_start, machine_end), bench::QuietThresholds{});
      summary.interactive = interactive_summary(interactive, session, options);
#if ENGINE_VIEW_ANIMATION
      if (animated) summary.animation = view::animation_summary(*animated, rendered);
#endif
      summary.time_lapse = renderer::time_lapse_summary(time_lapse, view_renderer.stats(), scene);
      summary.sun =
          renderer::sun_summary(resolved.settings, day_state(sun, world), view_renderer.stats());
      summary.medium = medium_summary(medium, view_renderer.stats());  // brief-volumetrics
      summary.flora = flora_summary(view_renderer.scene());
      summary.live_water = view::live_water_summary();  // W191: null without a domain
#if ENGINE_VIEW_WORLD
      if (view_world.valid()) summary.world = view_world.summary_json();
#endif
      summary.presentation = presentation_summary(
          options, swapchain, std::span<const scene::FrameRecord>(records.data(), records.size()),
          swapchain.chains_created() > 0 ? swapchain.chains_created() - 1 : 0,
          pace_display ? &pacer : nullptr, static_cast<u32>(ceiling_hz), ceiling_waits,
          fullscreen_toggles);
      summary.output = output_summary(view_renderer, resolved, options, &swapchain,
                                      window_capture_levels, hdr_metadata_set);
      const io::Status status = view::write_benchmark(
          options.benchmark, std::span<const scene::FrameRecord>(records.data(), records.size()),
          write_json(schema::to_json(summary), JsonWriteOptions{.pretty = false}));
      if (status != io::Status::Ok) {
        exit_code = fail("benchmark", std::string("cannot write ") + options.benchmark + ": " +
                                          io::status_name(status));
      }
    }
  } while (false);
  // However the block ended, nothing pumps through `load` any more and the record stops.
  profiling::progress_set_pump(nullptr, nullptr);
  profiling::progress_stop();
  load.presenter.destroy();
  std::string loading_text;
  {
    JsonValue block = load.summary_json(options.load_on_main);
    block.set("plan", load_plan_source);
    block.set("ready_milestone", std::string(view::k_startup_milestones[load_ready_rung]));
    const auto from_main = [](i64 ns) {
      return ns > 0 ? JsonValue(static_cast<f64>(ns - g_main_ns) / 1.0e6) : JsonValue::null();
    };
    block.set("loading_from_main_ms", from_main(load.started_ns));
    block.set("controllable_from_main_ms", from_main(load_controllable_ns));
    block.set("ready_from_main_ms", from_main(load_ready_ns));
    block.set("first_game_tick", game_first_tick());
    loading_text = write_json(block, JsonWriteOptions{.pretty = false});
  }
  view::memory_report().take("exit", &device, &scene);  // a window logs its lines (memory_report.h)
  const std::string memory_text =  // and its summary line carries the block (null off)
      write_json(view::memory_report().block(), JsonWriteOptions{.pretty = false});
  // `--startup-trace` in a window: the same block an offscreen run's summary carries (null off).
  std::string startup_text;
  {
    std::string why;
    startup_text = write_json(startup.finish(&why), JsonWriteOptions{.pretty = false});
    if (!why.empty()) std::fprintf(stderr, "engine-view: --startup-trace: %s\n", why.c_str());
  }

  const renderer::Stats stats = view_renderer.stats();
  // The chain's bytes move with its capacity, so the figure is the run's last, not the load's.
  if (stats.rt.bytes > 0) rt_bytes = stats.rt.bytes;
  const std::string rt_text = write_json(rt_summary(stats.rt), JsonWriteOptions{.pretty = false});
  g_report.runs = renderer::runs_summary(stats);  // T216: the report carries the runs too
  const std::string runs_text = write_json(g_report.runs, {.pretty = false});
  const std::string pairs_text =
      write_json(scene.pair_summary(), JsonWriteOptions{.pretty = false});
  const std::string shadow_fit_text = shadow_fit_json(resolved, view_renderer);
  // The process's own footprint, read before anything is torn down: with a container-backed page
  // source this is the number the whole change is about, so it is taken where it still means
  // something. The peak beside it says whether the load ever *materialized* what it then freed.
  const u64 host_memory = platform::process_memory_bytes();
  const u64 host_memory_peak = platform::peak_process_memory_bytes();
  // What the picture was quantized into, read while the swapchain still says.
  const std::string output_text =
      write_json(schema::to_json(output_summary(view_renderer, resolved, options, &swapchain,
                                                window_capture_levels, hdr_metadata_set)),
                 JsonWriteOptions{.pretty = false});
#if ENGINE_VIEW_WORLD
  view_world.close_log();  // the world log's summary line, while the world is still whole
#endif
#if ENGINE_VIEW_VOLUMETRICS
  medium.pass.destroy();  // brief-volumetrics: its frame pass and buffers, before the renderer
#endif
#if ENGINE_VIEW_WALK_PHYSICS
  collision_draw.draw.destroy();  // P62: its frame pass and buffers, before the renderer
#endif
  view::live_water_end(view_renderer);  // W191: its frame step and buffers, before the renderer
  view_renderer.destroy();
  page_source.destroy();
  scene.destroy();
  swapchain.destroy();
  window::vulkan::destroy_surface(device.handles().instance, surface);
  window.destroy();         // before an untaken early compile is waited for (R205, renderer.md)
  early_resolve.destroy();  // and the early pipeline before its device
  device.destroy();
  window::shutdown();

  if (exit_code == 0) {
    const f64 seconds = static_cast<f64>(finished_ns - started_ns) / 1.0e9;
    const f64 avg_ms = rendered > 0 ? seconds * 1000.0 / static_cast<f64>(rendered) : 0.0;
    const u32 visible_min = stats.visible_min == ~u32{0} ? 0u : stats.visible_min;
    // The one block of the line with nulls in it, so it is built rather than formatted.
    JsonValue machine = JsonValue::object();
    machine.set("start", bench::machine_state_json(machine_start));
    machine.set("end", bench::machine_state_json(machine_end));
    const std::string machine_text = write_json(machine, JsonWriteOptions{.pretty = false});
    // stdout is the summary; the caveat goes beside it on stderr, the same line and the same
    // thresholds the bench harness prints — **before** the summary, which is the last thing out
    // and goes out whole. Scripts and the end-to-end tests read the last line of the two streams
    // merged, and stdout into a pipe is fully buffered: printed first and flushed at exit, as it
    // used to be, a summary longer than the buffer (an interactive one is) had the caveat spliced
    // into its middle.
    (void)bench::warn_if_busy(bench::worst_of(machine_start, machine_end), bench::QuietThresholds{},
                              stderr);
    // The measurement rule (ADR-0064): the `reconstruction` block, then the times as `gpu_ms` for
    // a native measurement and under `reconstructed` for any other (renderer::measurement_keys).
    const auto measured = renderer::measurement_keys(stats.last.reconstruction);
    const std::string summary_text = format_text(
        "{\"frames\":%llu,\"seconds\":%.3f,\"avg_ms\":%.3f,\"width\":%u,\"height\":%u,"
        "\"clusters\":%u,\"leaf_clusters\":%u,\"triangles\":%u,\"lod_levels\":%u,\"build_ms\":%.1f,"
        "\"mesh_primitives\":%u,\"mesh_cache\":\"%s\",\"meshes\":%u,\"instances\":%u,\"pairs\":%u,"
        "\"cull\":%s,\"occlusion\":%s,\"cone\":%s,\"lod_px\":%.2f,\"raster\":\"%s\","
        "\"shadows\":\"%s\",\"shadow_casters\":%s,\"shadow_cascades\":%u,\"shadow_map\":%u,"
        "\"shadow_fit\":%s,\"sw_px\":%.1f,"
        "\"visible_hw_last\":%u,\"visible_pass2_last\":%u,\"visible_sw_last\":%u,"
        "\"visible_pairs_last\":%u,\"shadow_casters_last\":%u,\"shadow_pairs_last\":%u,"
        "\"shadow_pairs_per_cascade_last\":[%u,%u,%u,%u],"
        "\"shadow_fallback_last\":%u,\"visible_min\":%u,"
        "\"visible_max\":%u,\"triangles_hw_last\":%u,\"vertex_fallback_last\":%u,"
        "\"deform\":\"%s\",\"deform_pool_bytes\":%llu,"
        "\"deform_whole_mesh_bytes\":%llu,\"deform_pool_used_bytes\":%llu,"
        "\"deform_pool_peak_bytes\":%llu,\"deform_entries\":%u,"
        "\"deform_overflow_entries\":%u,\"deform_overflow_bytes\":%llu,"
        "\"morph_channels\":%u,\"morph_static_cache_bytes\":%llu,"
        "\"morph_cached_instances\":%u,\"morph_clip\":\"%s\",\"rt_templates\":%s,"
        "\"skinned_instances\":%u,\"joints\":%u,\"clip\":\"%s\",\"anim\":%s,"
        "\"template_bytes\":%llu,\"rt_bytes\":%llu,\"geometry_bytes\":%llu,\"stream_bytes\":%llu,"
        "\"textures\":{\"built\":%u,\"decoded\":%u,\"distinct\":%u,\"shared\":%u,\"bytes\":%llu,"
        "\"bytes_saved\":%llu,\"sharing\":%s,\"normal_variance\":%u,\"normal_variance_bytes\":%llu}"
        ","
        "\"rt\":%s,\"runs\":%s,\"pair_breakdown\":%s,\"views\":%s,\"streaming\":%s,"
        "\"host_memory\":{\"bytes\":%llu,\"peak_bytes\":%llu},"
        "\"gpu_memory\":{\"budget_mib\":%llu,\"used_mib\":%llu,"
        "\"device_local_total_mib\":%llu},\"machine_state\":%s,"
        "%s{\"cull\":%.4f,\"hw\":%.4f,\"sw\":%.4f,\"hiz\":%.4f,\"resolve\":%.4f,"
        "\"rt\":%.4f,\"clas\":%.4f,\"deform\":%.4f,\"deform_alloc\":%.4f,"
        "\"trace\":%.4f,\"shadow\":%.4f,\"shadow_cull\":%.4f,\"motion\":%.4f,\"total\":%.4f,"
        "\"frames\":%llu}%s,\"captured\":%s,\"interactive\":%s,\"time_lapse\":%s,\"sun\":%s,"
        "\"output\":%s,\"medium\":%s,\"flora\":%s,\"loading\":%s,\"startup\":%s,"
        "\"memory\":%s}\n",
        static_cast<unsigned long long>(rendered), seconds, avg_ms, extent_width, extent_height,
        scene_data.cluster_count(), scene_data.leaf_count(), scene_data.lod.leaf_triangle_count,
        scene_data.lod.level_cluster_counts.size(), static_cast<f64>(scene_data.build_ns) / 1.0e6,
        scene_data.mesh_primitives, scene_data.mesh_cache, scene_data.parts.size(),
        scene_data.instances.size(), scene_data.pair_count,
        resolved.settings.cull ? "true" : "false", resolved.occlusion ? "true" : "false",
        resolved.settings.cone ? "true" : "false", static_cast<f64>(resolved.settings.lod_px),
        renderer::raster_name(resolved.settings.raster), renderer::resolved_shadow_name(resolved),
        resolved.casters ? "true" : "false", resolved.shadow_cascades,
        resolved.csm ? resolved.settings.shadow_map : 0u, shadow_fit_text.c_str(),
        static_cast<f64>(resolved.settings.sw_px), stats.visible_hw, stats.visible_pass2,
        stats.visible_sw, stats.visible_pairs(), stats.shadow_casters, stats.shadow_pairs,
        stats.shadow_pairs_per_cascade[0], stats.shadow_pairs_per_cascade[1],
        stats.shadow_pairs_per_cascade[2], stats.shadow_pairs_per_cascade[3], stats.shadow_fallback,
        visible_min, stats.visible_max, stats.triangles_hw, stats.vertex_fallback,
        renderer::deform_name(resolved.settings),
        static_cast<unsigned long long>(deform_pool_bytes),
        static_cast<unsigned long long>(deform_whole_mesh_bytes),
        static_cast<unsigned long long>(u64{stats.deform_vertices} * 3 * sizeof(f32)),
        static_cast<unsigned long long>(u64{stats.deform_peak_vertices} * 3 * sizeof(f32)),
        stats.deform_entries, stats.deform_overflow_entries,
        static_cast<unsigned long long>(u64{stats.deform_overflow_vertices} * 3 * sizeof(f32)),
        morph_channels, static_cast<unsigned long long>(static_cache_bytes),
        static_cached_instances, morph_clip_text.c_str(),
        resolved.settings.rt_templates ? "true" : "false", skinned_instances, joint_matrices,
        clip_text.c_str(), anim_text.c_str(), static_cast<unsigned long long>(template_bytes),
        static_cast<unsigned long long>(rt_bytes), static_cast<unsigned long long>(geometry_bytes),
        static_cast<unsigned long long>(stream_bytes), textures_built, textures_decoded,
        textures_built + textures_decoded, textures_shared,
        static_cast<unsigned long long>(texture_bytes),
        static_cast<unsigned long long>(texture_bytes_saved),
        resolved.settings.share_textures ? "true" : "false", normal_variance_textures,
        static_cast<unsigned long long>(normal_variance_bytes), rt_text.c_str(), runs_text.c_str(),
        pairs_text.c_str(), views_text.c_str(), streaming_text.c_str(),
        static_cast<unsigned long long>(host_memory),
        static_cast<unsigned long long>(host_memory_peak),
        static_cast<unsigned long long>(stats.gpu_memory.budget_mib),
        static_cast<unsigned long long>(stats.gpu_memory.used_mib),
        static_cast<unsigned long long>(stats.gpu_memory.device_local_total_mib),
        machine_text.c_str(), measured.open.c_str(), stats.cull_ms(), stats.hw_ms(), stats.sw_ms(),
        stats.hiz_ms(), stats.resolve_ms(), stats.rt_ms(), stats.clas_ms(), stats.deform_ms(),
        stats.deform_alloc_ms(), stats.trace_ms(), stats.shadow_ms(), stats.shadow_cull_ms(),
        stats.motion_ms(), stats.total_ms(), static_cast<unsigned long long>(stats.timed_frames),
        measured.close, captured ? "true" : "false", interactive_text.c_str(),
        time_lapse_text.c_str(), sun_text.c_str(), output_text.c_str(), medium_text.c_str(),
        flora_text.c_str(), loading_text.c_str(), startup_text.c_str(), memory_text.c_str());
    view::print_solo_summary();  // stderr's lines first: the summary is the run's last line
    std::fputs(summary_text.c_str(), stdout);
    g_report.summary_line = summary_text.substr(0, summary_text.find_last_not_of('\n') + 1);
    std::fflush(stdout);
  }
  log::remove_sink(&stderr_sink);
  return exit_code;
}

}  // namespace
