#include "render_methods.h"

#include "host_state.h"

#include <core/hash/hash.h>
#include <core/json/json_value.h>
#include <core/log/log.h>
#include <core/memory/memory.h>
#include <core/profiling/startup_trace.h>
#include <core/time/time.h>
#include <domain/gfx/cluster_cull.h>
#include <domain/gfx/pipeline_batch.h>
#include <domain/gfx/pipeline_cache.h>
#include <domain/gfx/test_profile.h>
#include <domain/protocol/paths.h>
#include <domain/protocol/session.h>
#include <domain/scene_gen/derived_root.h>
#include <foundation/bench/machine_state.h>
#include <foundation/image/decode.h>
#include <foundation/image/metrics.h>
#include <foundation/image/png.h>
#include <foundation/io/roots.h>
#include <foundation/io/vfs.h>
#include <systems/renderer/camera_path.h>
#include <systems/renderer/capture.h>
#include <systems/renderer/flythrough.h>
#include <systems/renderer/named_parts.h>
#include <systems/renderer/scene_pipeline_cache.h>
#include <systems/renderer/settings.h>
#include <systems/renderer/settings_swap.h>

#include <atomic>
#include <cmath>
#include <cstring>
#include <limits>
#include <optional>
#include <schemas/scene.h>

namespace engine::host {

namespace {

ENGINE_LOG_CATEGORY_DEFINE(log_render, "host.render");

// `Context::app` is the host's whole state (host_state.h); the renderer's part of it is here.
RenderHost* host_of(protocol::Context& ctx) {
  return ctx.app != nullptr ? &static_cast<HostState*>(ctx.app)->render : nullptr;
}

protocol::RpcError unavailable(std::string message) {
  return protocol::make_error(protocol::codes::k_render_unavailable, std::move(message));
}

protocol::RpcError invalid(std::string message) {
  return protocol::make_error(protocol::codes::k_invalid_argument, std::move(message));
}

// A scene id the host does not hold. 1003 NotFound either way — an unloaded id and one that never
// existed name nothing alike, and a client already tells "no such scene" apart by that code — but
// the message says which, because "no scene scene3" right after loading scene3 reads like a bug
// when the truth is that something unloaded it.
protocol::RpcError missing_scene(const RenderHost* host, std::string_view id) {
  std::string message = "no scene " + std::string(id);
  if (host != nullptr && host->unloaded(id)) {
    message += ": it was unloaded; render.load it again";
  }
  return protocol::make_error(protocol::codes::k_not_found, std::move(message));
}

// This process's device-local memory in use, as the driver reports it, when a device is open and
// has VK_EXT_memory_budget. Opens nothing.
std::optional<u64> gpu_used_bytes(const RenderHost& host) {
  const gfx::Device* device = host.open_device();
  gfx::MemoryBudget budget;
  if (device == nullptr || !device->memory_budget(budget) || !budget.valid) return std::nullopt;
  return budget.used_bytes;
}

// Where a writer's files go (protocol.md, "The host's file roots"): `out_dir` admitted for making
// a directory under a writable root, the host's `out/` when it is empty, and `name` one plain file
// name, so "../../x" cannot climb out of a directory that was checked (the survey's rows 10, 14).
bool admit_output_dir(protocol::Context& ctx, std::string_view session, const std::string& out_dir,
                      const std::string& name, io::Admitted& dir, protocol::RpcError& error) {
  if (!name.empty() &&
      (name == "." || name == ".." || name.find('/') != std::string::npos ||
       name.find('\\') != std::string::npos || io::check_path_text(name) != io::Refusal::none)) {
    error = invalid("name must be one plain file name, with no directory, '..' or device name");
    return false;
  }
  return protocol::admit_client_path(ctx, "out_dir", out_dir.empty() ? "out://" : out_dir,
                                     protocol::client_base(ctx, session),
                                     io::Access::make_directory, dir, error);
}

// A `file://` URI of a native path, which is what a client needs to open the file without
// guessing at the host's path syntax. Backslashes become forward slashes, a Windows drive path
// gets the third slash, and the characters a URI cannot carry raw are percent-encoded.
std::string file_uri(std::string_view path) {
  std::string out = path.starts_with("/") ? "file://" : "file:///";
  for (const char c : path) {
    const unsigned char u = static_cast<unsigned char>(c);
    if (c == '\\') {
      out.push_back('/');
    } else if (u <= 0x20 || u >= 0x7f || c == '"' || c == '#' || c == '%' || c == '<' || c == '>' ||
               c == '?' || c == '{' || c == '}' || c == '|' || c == '^' || c == '`') {
      char escape[4] = {};
      std::snprintf(escape, sizeof(escape), "%%%02X", u);
      out += escape;
    } else {
      out.push_back(c);
    }
  }
  return out;
}

// A call's request: the scene's own (what `render.load` was asked), or the call's `settings` in its
// place, with the call's clock, and the settings it comes to against the loaded scene. Every word
// of the translation is the renderer's (`renderer::read_protocol_settings`, `settings_for`,
// systems/renderer/request.h), which engine-view's flags go through too, so the two hosts cannot
// read one request two ways.
bool call_request(const RenderHost::Scene& scene,
                  const std::optional<protocol::RenderSettings>& settings,
                  const protocol::RenderClock& clock, renderer::RenderRequest& request,
                  renderer::RenderSettings& for_scene, protocol::RpcError& error) {
  request = scene.request;
  std::string message;
  if (settings.has_value() && !renderer::read_protocol_settings(*settings, request, message)) {
    error = invalid(std::move(message));
    return false;
  }
  if (!renderer::read_protocol_clock(clock, request.clock, message)) {
    error = invalid(std::move(message));
    return false;
  }
  // A date with no sky to move changes nothing (T239), which the log says once a process, as
  // engine-view says it of its exposure flags.
  static std::atomic<bool> said_date{false};
  if (request.clock.date.has_value() && !scene.data.sky.has_value() && !said_date.exchange(true)) {
    ENGINE_LOG_INFO(log_render, "clock.date given for a scene with no sky: it changes nothing",
                    log::field("scene", scene.id));
  }
  if (!settings.has_value()) {
    for_scene = scene.requested;
    return true;
  }
  if (!renderer::settings_for(request, scene.data, for_scene, &message)) {
    error = invalid("settings.morph: " + message);
    return false;
  }
  return true;
}

// Before a frame of a call: the world's tiles follow the camera by the ring's first-fill rule (this
// host has no world ring), and the motion moves a sixtieth of a second on — what engine-view does
// before every frame of an offscreen run.
void step_ground(RenderHost::Scene& scene, const renderer::Camera& camera) {
  if (scene.ground == nullptr) return;
  scene.ground->follow_tiles(camera.position);
  scene.ground->frame(camera);
}

// A flight's hook for the same step (`FlightOptions::before_frame`).
bool ground_before_frame(void* context, const renderer::FlightStep& step, std::string*) {
  step_ground(*static_cast<RenderHost::Scene*>(context), step.camera);
  return true;
}

// "none", "mesh", "levels", "rings" or "tiles": how the resolved settings draw the scene's ground.
const char* ground_name(const renderer::SceneData& data, const renderer::ResolvedSettings& r) {
  if (!data.terrain.enabled) return "none";
  return r.terrain_tiles    ? "tiles"
         : r.terrain_rings  ? "rings"
         : r.terrain_levels ? "levels"
                            : "mesh";
}

// The moving ground's block of the statistics, under the keys engine-view's `time_lapse` has.
void fill_ground(const RenderHost::Scene& scene, protocol::RenderStats& out) {
  if (scene.ground == nullptr || !scene.ground->active() || scene.gpu == nullptr ||
      scene.view == nullptr) {
    return;
  }
  const renderer::TerrainMotion& motion = scene.ground->motion();
  protocol::RenderGroundStats ground;
  ground.layout = renderer::ground_layout(motion);
  ground.far_levels = motion.level_set() != nullptr ? motion.level_set()->far_levels() : 0u;
  ground.rate = motion.config().rate;
  ground.game_time_s = motion.game_time_s();
  ground.ground_time_s = scene.gpu->ground_time_s();
  ground.levels = motion.level_count();
  if (motion.has_rings()) {
    const renderer::TerrainMotion::RingStats& r = motion.ring_stats();
    ground.chunks = r.chunks_resident;
    ground.rebuilds = r.rebuilds;
    ground.swaps = r.swaps;
    ground.failed = r.failed;
    ground.device_bytes = scene.gpu->terrain_ring_bytes();
    ground.max_lag_m = motion.max_layout_lag_m();
    ground.max_lag_frames = motion.max_layout_lag_frames();
  }
  ground.upload_bytes = scene.view->stats().terrain_upload_bytes;
  out.ground = std::move(ground);
}

// The statistics of a run, including the per-view breakdown. The view set is passed beside them
// because the layout's name and the Panini oversampling factor live there rather than in `Stats`.
void fill_stats(const renderer::Stats& in, const renderer::ViewSet& views,
                protocol::RenderStats& out) {
  out.frames = in.frames;
  out.visible_hw = in.visible_hw;
  out.visible_pass2 = in.visible_pass2;
  out.visible_sw = in.visible_sw;
  out.triangles_hw = in.triangles_hw;
  out.vertex_fallback = in.vertex_fallback;
  out.visible_pairs = in.visible_pairs();
  out.shadow_casters = in.shadow_casters;
  out.shadow_pairs = in.shadow_pairs;
  out.shadow_fallback = in.shadow_fallback;
  out.visible_min = in.visible_min == ~u32{0} ? 0u : in.visible_min;
  out.visible_max = in.visible_max;
  out.cpu_ms_per_frame = in.cpu_ms_per_frame();
  // Every bucket of the pass list (R258; renderer.md, "The pass list"), the timed frames' mean, as
  // engine-view's record names them: a bucket the list gains and `RenderGpuMs` lacks does not
  // compile, so the protocol's result can no longer fall behind the record.
#define ENGINE_HOST_PASS_MS(name, top) out.gpu_ms.name = in.gpu_##name / in.timed();
  ENGINE_RENDERER_PASS_BUCKETS(ENGINE_HOST_PASS_MS)
#undef ENGINE_HOST_PASS_MS
  out.gpu_ms.frames = in.timed_frames;
  // A sky's frame, under engine-view's `sun.sky` keys (renderer::SkyStats).
  if (in.sky.active) {
    protocol::RenderSkyStats sky;
    sky.time_s = in.sky.time_s;
    sky.day_of_year = in.sky.day_of_year;
    sky.hour = in.sky.hour;
    sky.sun_azimuth_deg = in.sky.sun_azimuth_deg;
    sky.sun_elevation_deg = in.sky.sun_elevation_deg;
    sky.moon_azimuth_deg = in.sky.moon_azimuth_deg;
    sky.moon_elevation_deg = in.sky.moon_elevation_deg;
    sky.moon_lit = in.sky.moon_lit;
    sky.moon_key = in.sky.moon_key;
    sky.ev100 = in.sky.ev100;
    sky.lux = in.sky.lux;
    sky.sky_lux = in.sky.sky_lux;
    sky.exposure = in.sky.exposure;
    out.sky = std::move(sky);
  }
  out.gpu_memory.budget_mib = in.gpu_memory.budget_mib;
  out.gpu_memory.used_mib = in.gpu_memory.used_mib;
  out.gpu_memory.device_local_total_mib = in.gpu_memory.device_local_total_mib;
  out.view_layout = renderer::view_layout_name(views.layout());
  out.oversample = views.oversample();
  // Geometry residency, in the shape and under the key names engine-view's `streaming` summary
  // object uses, so one reader serves both hosts. `from_file` becomes a word rather than a flag
  // because "host" and "file" are two different sources and not the presence or absence of one.
  const renderer::StreamStats& stream = in.stream;
  out.stream.pages_total = stream.pages_total;
  out.stream.pages_resident = stream.pages_resident;
  out.stream.pages_pinned = stream.pages_pinned;
  out.stream.page_slots = stream.page_slots;
  out.stream.pending = stream.pending;
  out.stream.requests = stream.requests;
  out.stream.uploads = stream.uploads;
  out.stream.uploads_bytes = stream.uploads_bytes;
  out.stream.evictions = stream.evictions;
  out.stream.stale = stream.stale;
  out.stream.overflows = stream.overflows;
  out.stream.frames_to_converge = stream.frames_to_converge;
  out.stream.resident_bytes = stream.resident_bytes;
  out.stream.page_bytes = stream.page_bytes;
  out.stream.budget_bytes = stream.budget_bytes;
  out.stream.source = stream.from_file ? "file" : "host";
  out.stream.file_reads = stream.file_reads;
  out.stream.file_bytes = stream.file_bytes;
  out.stream.host_bytes_freed = stream.host_bytes_freed;
  out.stream.load_waits = stream.load_waits;
  out.stream.loads_in_flight = stream.loads_in_flight;
  out.stream.pool_pages = stream.pool_pages;
  out.stream.steals = stream.steals;
  // The ray tracing chain, under engine-view's `rt` summary keys.
  const renderer::RtStats& rt = in.rt;
  out.rt.caster_index_fallbacks = rt.caster_index_fallbacks;
  out.rt.frame_estimate = rt.frame_estimate;
  out.rt.bytes_per_cluster = rt.bytes_per_cluster;
  out.rt.geometry_index_max = rt.geometry_index_max;
  out.rt.geometry_index_required = rt.geometry_index_required;
  out.rt.geometry_index_limit = rt.geometry_index_limit;
  out.rt.capacity = rt.capacity;
  out.rt.peak_capacity = rt.peak_capacity;
  out.rt.limit = rt.limit;
  out.rt.union_clusters = rt.union_clusters;
  out.rt.bytes = rt.bytes;
  out.rt.peak_bytes = rt.peak_bytes;
  out.rt.built_last = rt.built;
  out.rt.wanted_last = rt.wanted;
  out.rt.peak_wanted = rt.peak_wanted;
  out.rt.grows = rt.grows;
  out.rt.shrinks = rt.shrinks;
  out.rt.overflow_frames = rt.overflow_frames;
  out.rt.dropped_instances = rt.dropped_instances;
  out.rt.dropped_caster_instances = rt.dropped_caster_instances;
  const f64 timed = in.timed();
  out.views.clear();
  for (u32 v = 0; v < in.view_count; ++v) {
    const renderer::ViewStats& s = in.views[v];
    protocol::RenderViewStats entry;
    entry.x = s.x;
    entry.y = s.y;
    entry.width = s.width;
    entry.height = s.height;
    entry.source_width = s.source_width;
    entry.source_height = s.source_height;
    entry.lod_scale = s.lod_scale;
    entry.shading_rate = s.shading_rate;
    entry.visible_hw = s.visible_hw;
    entry.visible_pass2 = s.visible_pass2;
    entry.visible_sw = s.visible_sw;
    entry.visible_pairs = s.visible_pairs();
    entry.shadow_casters = s.shadow_casters;
    entry.cull_ms = s.gpu_cull / timed;
    entry.hw_ms = s.gpu_hw / timed;
    entry.sw_ms = s.gpu_sw / timed;
    entry.hiz_ms = s.gpu_hiz / timed;
    entry.resolve_ms = s.gpu_resolve / timed;
    entry.deform_ms = s.gpu_deform / timed;
    entry.trace_ms = s.gpu_trace / timed;
    entry.total_ms = s.gpu_sum() / timed;
    out.views.push_back(entry);
  }
}

// One spelling of the machine state for both hosts (foundation/bench/machine_state.h): the
// protocol struct is the same fields as the bench harness's JSON, so a renderer measurement and
// a CPU benchmark carry the same caveat in the same shape.
protocol::MachineState machine_state_of(const bench::MachineState& in) {
  protocol::MachineState out;
  if (in.cpu_valid) {
    out.cpu_total_pct = in.cpu_total_pct;
    out.cpu_own_pct = in.cpu_own_pct;
    out.cpu_others_pct = in.cpu_others_pct;
  }
  if (in.gpu_valid) {
    out.gpu_util_pct = in.gpu_util_pct;
    out.gpu_memory_used_mib = in.gpu_memory_used_mib;
    out.gpu_memory_total_mib = in.gpu_memory_total_mib;
  }
  if (in.session_locked != bench::Tristate::Unknown) {
    out.session_locked = in.session_locked == bench::Tristate::Yes;
  }
  return out;
}

// The schema's reference block into the renderer's settings, with the bounds a caller can get
// wrong. `spp` is capped rather than unbounded because a reference render is minutes of GPU work
// and a typo should not take the host out for an hour.
bool read_reference(const protocol::RenderReference& in, u64 frame,
                    renderer::ReferenceSettings& out, protocol::RpcError& error) {
  out = renderer::ReferenceSettings{};
  if (in.spp == 0 || in.spp > 65536) {
    error = invalid("reference.spp must be within 1..65536");
    return false;
  }
  if (in.bounces > 64) {
    error = invalid("reference.bounces must be at most 64");
    return false;
  }
  if (in.batch == 0 || in.batch > in.spp) {
    error = invalid("reference.batch must be within 1..spp");
    return false;
  }
  out.spp = in.spp;
  out.max_bounces = in.bounces;
  out.finest = in.finest;
  out.seed = in.seed;
  out.batch = in.batch;
  out.frame_index = frame;
  return true;
}

void fill_metrics(const image::ImageMetrics& in, protocol::RenderMetrics& out) {
  out.identical = !std::isfinite(in.psnr);
  if (!out.identical) out.psnr = static_cast<f64>(in.psnr);
  out.ssim = static_cast<f64>(in.ssim);
  out.flip_mean = static_cast<f64>(in.flip_mean);
  out.flip_p95 = static_cast<f64>(in.flip_percentile);
  out.flip_max = static_cast<f64>(in.flip_max);
  out.flip_weighted_mean = static_cast<f64>(in.flip_weighted_mean);
}

// An RGBA8 buffer as an image the metrics take, without a round trip through a file.
image::Image image_of(u32 width, u32 height, const Vector<u8>& rgba) {
  image::Image out;
  out.width = width;
  out.height = height;
  out.channels = 4;
  out.pixels.resize(rgba.size());
  std::memcpy(out.pixels.data(), rgba.data(), rgba.size());
  return out;
}

renderer::Camera camera_of(const RenderHost::Scene& scene,
                           const std::optional<protocol::RenderCamera>& explicit_camera,
                           const std::optional<protocol::RenderOrbit>& orbit) {
  // The shared request's reader (request.h): the orbit is engine-view's to the bit.
  return renderer::read_protocol_camera(scene.data,
                                        explicit_camera.has_value() ? &*explicit_camera : nullptr,
                                        orbit.has_value() ? &*orbit : nullptr);
}

// **The camera a frame was drawn with** (roadmap A32, `RenderFramedCamera`): what a client sends
// back as a `RenderCamera` to draw the same view again. `fov_deg` is the float whose radians are
// the camera's own `fov_y` — the plain conversion can land a float step off, and a view that comes
// back one step wider is not the same view — and yaw and pitch are engine-view's fly convention,
// forward = (-cos p sin y, sin p, -cos p cos y), worked out in f64 from the two world positions.
protocol::RenderFramedCamera framed_camera(const renderer::Camera& camera) {
  protocol::RenderFramedCamera out;
  out.position = camera.position;
  out.target = camera.target;
  out.znear = camera.znear;
  f32 deg = static_cast<f32>(static_cast<f64>(camera.fov_y) * (180.0 / 3.14159265358979323846));
  for (u32 step = 0; step < 16 && radians(deg) != camera.fov_y; ++step) {
    deg = std::nextafter(deg, radians(deg) < camera.fov_y ? std::numeric_limits<f32>::infinity()
                                                          : -std::numeric_limits<f32>::infinity());
  }
  out.fov_deg = deg;
  // The roll (T239) by the same rule: the float whose radians are the camera's own.
  if (camera.roll != 0.0f) {
    f32 roll = static_cast<f32>(static_cast<f64>(camera.roll) * (180.0 / 3.14159265358979323846));
    for (u32 step = 0; step < 16 && radians(roll) != camera.roll; ++step) {
      roll =
          std::nextafter(roll, radians(roll) < camera.roll ? std::numeric_limits<f32>::infinity()
                                                           : -std::numeric_limits<f32>::infinity());
    }
    out.roll_deg = roll;
  }
  const DVec3 d = camera.target - camera.position;
  const f64 length = std::sqrt(d.x * d.x + d.y * d.y + d.z * d.z);
  if (length > 0.0) {
    const f64 y = d.y / length;
    const f64 to_deg = 180.0 / 3.14159265358979323846;
    out.pitch_deg = static_cast<f32>(std::asin(y < -1.0 ? -1.0 : (y > 1.0 ? 1.0 : y)) * to_deg);
    out.yaw_deg = static_cast<f32>(std::atan2(-d.x, -d.z) * to_deg);
  }
  return out;
}

// render.load keeps GPU upload lazy, but its answer needs the same final terrain account as
// GpuScene::create. Prepare a CPU layout at the default camera, with no motion or GPU device work.
// The load has no view, and F20's optional far-ground error rule needs a pixel height to project
// its envelope, so the layout is predicted at engine-view's default 720 rows: a call at another
// height or camera resolves its own, and the load's `shadow_casters` and `pair_breakdown` are a
// prediction of that (docs/subsystems/apps.md, "Pair reporting").
constexpr u32 k_load_reference_height = 720;

bool resolve_load_settings(const renderer::RenderSettings& settings, const gfx::Device& device,
                           const renderer::SceneData& data, renderer::ResolvedSettings& resolved,
                           JsonValue& pairs, std::string& error) {
  renderer::resolve_settings(settings, device.features(), &data, resolved);
  renderer::MovingGround ground;
  if (renderer::check_availability(resolved, device.features()) ==
          renderer::RenderAvailability::Ok &&
      !ground.prepare(data, resolved, renderer::read_protocol_camera(data, nullptr, nullptr),
                      &error, false, k_load_reference_height))
    return false;
  auto* levels = ground.level_set();
  const auto account = renderer::account_pairs(data, resolved, levels);
  renderer::resolve_settings(settings, device.features(), &data, resolved, &account);
  pairs = renderer::pair_account_summary(account, levels);
  return true;
}

// Fills the load's answer from a registered scene.
void fill_scene_info(const RenderHost::Scene& scene, const gfx::Device& device,
                     protocol::RenderSceneInfo& out) {
  out.scene = scene.id;
  out.adapter = device.adapter().name;
  out.meshes = scene.data.parts.size();
  out.instances = scene.data.instances.size();
  out.pairs = scene.data.pair_count;
  out.clusters = scene.data.cluster_count();
  out.leaf_clusters = scene.data.leaf_count();
  out.triangles = scene.data.lod.leaf_triangle_count;
  out.lod_levels = scene.data.lod.level_cluster_counts.size();
  out.mesh_primitives = scene.data.mesh_primitives;
  out.mesh_cache = scene.data.mesh_cache;
  out.materials = scene.data.load.materials;
  out.build_ms = static_cast<f64>(scene.data.build_ns) / 1.0e6;
  // `RenderSceneInfo.center` is a `worldpos` (version 3, ADR-0053): the scene's f64 centre as it
  // is.
  out.center = scene.data.center;
  out.radius = scene.data.radius;
  out.raster = renderer::raster_name(scene.resolved.settings.raster);
  out.shadows = renderer::resolved_shadow_name(scene.resolved);
  out.cull = scene.resolved.settings.cull;
  out.occlusion = scene.resolved.occlusion;
  out.deform = renderer::deform_name(scene.resolved.settings);
  out.rt_templates = scene.resolved.settings.rt_templates;
  out.shadow_casters = scene.resolved.casters;
  out.pair_breakdown = scene.pair_breakdown;
  out.sky = scene.data.sky.has_value();
  if (scene.data.terrain.enabled) out.ground_time_s = scene.data.terrain.time_s;
  out.ground = ground_name(scene.data, scene.resolved);
  if (scene.document != nullptr) {
    out.session = scene.session;
    out.revision = scene.document->revision;
    out.left_out = scene.document->left_out;
  }
}

// ---- render.load {session} ---------------------------------------------------------------------
//
// A session's document as the scene (docs/subsystems/doc_scene.md): the bridge reads every live
// `MeshPlacement` into a scene description with the document's directory as the path base, and the
// scene is registered like any other. Loading the **same session again** reads the document's
// change feed from the revision the scene shows: when the bridge says only transforms changed, the
// instances are placed again — in the host's `SceneData`, so a later rebuild for new settings or a
// new size starts from where they stand, and in the GPU scene when one exists — and the answer says
// how many moved; anything else (a placement created, deleted or pointed at another mesh, or a feed
// that no longer reaches back) reads the document again into the same scene id and says `rebuilt`.
// A client therefore holds one scene id per session for the session's life.
//
// A load that moved or rebuilt something publishes `event.scene` (domain/protocol/events.h) to the
// session's subscribers, so a second client showing the same scene — another shell, an agent —
// learns it changed without asking; a load that found nothing to do publishes nothing.
void publish_scene(protocol::Context& ctx, const protocol::RenderSceneInfo& info,
                   std::string_view session) {
  if (!info.rebuilt && info.moved == 0) return;
  if (ctx.events == nullptr || !ctx.events->wanted(protocol::EventKind::Scene, session)) return;
  protocol::SceneEvent event;
  event.session = std::string(session);
  event.scene = info.scene;
  event.change = info.rebuilt ? "rebuilt" : "moved";
  event.moved = info.moved;
  event.instances = info.instances;
  event.revision = info.revision;
  ctx.events->publish(protocol::EventKind::Scene, session, schema::to_json(event));
}

// A reader's or a loader's sentence about a session's scene, as a client may read it (paths.h,
// `shown_message`; protocol.md, "Paths a document's records hold"): each mesh by the record's
// spelling, the ground by its source's, and every other file under the host's roots by its root.
std::string shown_scene_message(const protocol::Context& ctx, const doc_scene::DocumentScene& scene,
                                std::string message) {
  Vector<protocol::ShownPath> named;
  for (u32 m = 0; m < scene.mesh_paths.size() && m < scene.desc.meshes.size(); ++m) {
    if (!scene.desc.meshes[m].empty())
      named.push_back(protocol::ShownPath{scene.desc.meshes[m], scene.mesh_paths[m]});
  }
  if (scene.desc.terrain.tiles.has_value() && !scene.heightfield.source.empty())
    named.push_back(
        protocol::ShownPath{scene.desc.terrain.tiles->heightfield, scene.heightfield.source});
  return protocol::shown_message(std::move(message),
                                 std::span<const protocol::ShownPath>(named.data(), named.size()),
                                 ctx.roots);
}

bool load_session(protocol::Context& ctx, RenderHost& host,
                  const protocol::RenderLoadParams& params, const renderer::RenderRequest& request,
                  gfx::Device& device, protocol::RenderSceneInfo& out, protocol::RpcError& error) {
  protocol::Session* session =
      ctx.sessions != nullptr ? ctx.sessions->require(params.session, error) : nullptr;
  if (session == nullptr) return false;
  if (params.grid_instances > 1 || !params.overlay.empty() || params.ground_time_s.has_value()) {
    error = invalid("grid_instances, overlay and ground_time_s do not apply to a session's scene");
    return false;
  }
  const doc::Document& document = session->document();
  RenderHost::Scene* scene = host.find_session(params.session);
  std::string message;
  if (scene != nullptr) {
    doc_scene::SceneChanges changes;
    if (!doc_scene::changes_since(document, *scene->document, changes, message)) {
      error = protocol::make_error(protocol::codes::k_internal_error, std::move(message));
      return false;
    }
    // Tile drawing changes the scene's source grid into a small hidden carrier at load.
    // Re-read even an unchanged document when that load intent changes.
    if (!changes.rebuild &&
        scene->request.settings.terrain_tiles == request.settings.terrain_tiles) {
      renderer::RenderSettings settings;
      if (!renderer::settings_for(request, scene->data, settings, &message)) {
        error = invalid("settings.morph: " + message);
        return false;
      }
      renderer::ResolvedSettings resolved;
      JsonValue pairs;
      if (!resolve_load_settings(settings, device, scene->data, resolved, pairs, message)) {
        error = invalid(std::move(message));
        return false;
      }
      if (const renderer::RenderAvailability a =
              renderer::check_availability(resolved, device.features());
          a != renderer::RenderAvailability::Ok) {
        error = unavailable(renderer::unavailable_reason(a, device));
        return false;
      }
      for (u32 i = 0; i < changes.moved.size(); ++i) {
        const u32 index = changes.moved[i];
        const renderer::SceneInstance& placement = changes.placements[i];
        if (index >= scene->data.instances.size() ||
            placement.mesh >= scene->data.mesh_fit.size()) {
          continue;
        }
        const Mat4& fit = scene->data.mesh_fit[placement.mesh];
        // With its lift, as the GPU's table has it (G301).
        renderer::place_scene_instance(scene->data.instances[index], placement, fit);
      }
      if (scene->view != nullptr && !changes.moved.empty() &&
          !scene->view->move_instances(changes.moved, changes.placements, &message)) {
        error = protocol::make_error(protocol::codes::k_internal_error, std::move(message));
        return false;
      }
      scene->request = request;
      scene->requested = settings;
      scene->resolved = resolved;
      scene->pair_breakdown = std::move(pairs);
      fill_scene_info(*scene, device, out);
      out.moved = static_cast<u32>(changes.moved.size());
      out.rebuilt = false;
      publish_scene(ctx, out, params.session);
      return true;
    }
  }
  auto described = std::make_unique<doc_scene::DocumentScene>();
  // The ground's set under the host's root (T104, T119): `render.load`'s `ddc`, else the host's
  // own derived-data root, else the document's `out/ddc` — never `<doc>/ddc` or a `ddc/` found by
  // walking up from the session, which no root admitted (protocol.md, "Where derived data goes").
  const std::string root = params.ddc.empty() ? protocol::derived_data_root(ctx, session)
                                              : scene_gen::document_derived_root(params.ddc, {});
  // The records' paths under the host's roots (record_paths.h; protocol.md, "Paths a document's
  // records hold"): a record whose path is refused is left out and counted, never opened.
  if (!doc_scene::read_document_scene(document, session->dir(), root, *described, message,
                                      ctx.roots)) {
    error = protocol::make_error(protocol::codes::k_document_error,
                                 shown_scene_message(ctx, *described, std::move(message)));
    return false;
  }
  renderer::SceneDesc desc = described->desc;
  desc.heightfield_grid = params.grid;
  desc.ddc = params.ddc;
  desc.cache = params.cache;
  desc.stream = request.settings.stream;
  desc.terrain_tiles = request.settings.terrain_tiles;
  desc.page_bytes = params.page_bytes;
  renderer::SceneData data;
  if (!renderer::load_scene(desc, data, message)) {
    error = protocol::make_error(protocol::codes::k_io_error,
                                 shown_scene_message(ctx, *described, std::move(message)));
    return false;
  }
  renderer::RenderSettings settings;
  if (!renderer::settings_for(request, data, settings, &message)) {
    error = invalid("settings.morph: " + message);
    return false;
  }
  renderer::ResolvedSettings resolved;
  JsonValue pairs;
  if (!resolve_load_settings(settings, device, data, resolved, pairs, message)) {
    error = invalid(std::move(message));
    return false;
  }
  if (const renderer::RenderAvailability a =
          renderer::check_availability(resolved, device.features());
      a != renderer::RenderAvailability::Ok) {
    error = unavailable(renderer::unavailable_reason(a, device));
    return false;
  }
  if (scene == nullptr) {
    scene = host.add_scene();
  } else {
    RenderHost::release(*scene);  // the GPU state goes; the id stays the session's
  }
  scene->kind = "session";
  // As the mesh and scene forms answer it: the root's name and a path under it, never the host's.
  scene->source = protocol::portable_path(ctx, session->dir());
  scene->session = params.session;
  scene->request = request;
  scene->requested = settings;
  scene->resolved = resolved;
  scene->pair_breakdown = std::move(pairs);
  scene->data = std::move(data);
  scene->document = std::move(described);
  // R381: named here and opened by the scene's first render (`ensure_renderer`), which makes the
  // first of its pipelines: a session's load starts no compile.
  scene->pipeline_list =
      renderer::scene_pipeline_list_for(device, desc, request.settings, gfx::Format::R8G8B8A8Unorm);
  fill_scene_info(*scene, device, out);
  out.moved = 0;
  out.rebuilt = true;
  ENGINE_LOG_INFO(log_render, "session scene loaded", log::field("scene", scene->id),
                  log::field("session", scene->session), log::field("instances", out.instances),
                  log::field("revision", out.revision));
  publish_scene(ctx, out, params.session);
  return true;
}

// ---- render.load -------------------------------------------------------------------------------

// `render.load` with `startup_trace` (protocol.schema, `RenderLoadParams.startup_trace`): the
// process's startup trace over the call, timed from its start, and its summary the answer's
// `startup` — engine-view's block, with the load's two milestones. Reset however the call ends.
constexpr const char* k_load_milestones[] = {"scene_read", "scene_loaded"};
struct LoadTrace {
  bool on = false;
  ~LoadTrace() {
    if (on) profiling::trace_reset();
  }
  JsonValue finish() {
    profiling::trace_stop();
    Vector<profiling::TraceEvent> events;
    profiling::trace_snapshot(events);
    JsonValue block = profiling::startup_summary_json(
        std::span<const profiling::TraceEvent>(events.data(), events.size()), k_load_milestones,
        "scene_loaded", profiling::trace_dropped());
    block.set("origin", "the call");
    profiling::trace_reset();
    on = false;
    return block;
  }
};

// **The live progress over the call** (roadmap W79; `render.progress`, protocol.md): the load's two
// stages at the same weight and its two milestones, finished when the call succeeds and stopped
// however it ends, so the record a later `render.progress` reads is this load's.
struct LoadProgressScope {
  bool ok = false;
  LoadProgressScope() {
    profiling::ProgressPlan plan;
    (void)plan.add_stage("scene file", 1.0);
    (void)plan.add_stage("load scene", 1.0);
    for (const char* m : k_load_milestones)
      (void)plan.add_milestone(m);
    (void)profiling::progress_start(plan);
  }
  ~LoadProgressScope() {
    if (ok) profiling::progress_finish();
    profiling::progress_stop();
  }
};

bool render_progress(protocol::Context&, protocol::RenderProgressResult& out, protocol::RpcError&) {
  profiling::LoadProgress p;
  profiling::progress_read(p);
  out.active = p.active;
  out.done = p.done;
  out.stage = p.stage;
  out.detail = p.detail;
  out.stages_done = p.stages_done;
  out.stages_expected = p.stages_expected;
  out.fraction = static_cast<f64>(p.fraction);
  out.milestones.clear();
  for (u32 i = 0; i < p.milestone_count && i < 32; ++i) {
    if (((p.milestones >> i) & 1u) != 0 &&
        i < sizeof(k_load_milestones) / sizeof(k_load_milestones[0]))
      out.milestones.push_back(k_load_milestones[i]);
  }
  out.bytes_read = p.bytes_read;
  out.items = p.items;
  out.elapsed_ms = static_cast<f64>(p.elapsed_ns) / 1.0e6;
  out.sequence = p.sequence;
  return true;
}

bool render_load_followed(protocol::Context& ctx, const protocol::RenderLoadParams& params,
                          protocol::RenderSceneInfo& out, protocol::RpcError& error);

bool render_load(protocol::Context& ctx, const protocol::RenderLoadParams& params,
                 protocol::RenderSceneInfo& out, protocol::RpcError& error) {
  LoadProgressScope load_progress;
  load_progress.ok = render_load_followed(ctx, params, out, error);
  return load_progress.ok;
}

bool render_load_followed(protocol::Context& ctx, const protocol::RenderLoadParams& params,
                          protocol::RenderSceneInfo& out, protocol::RpcError& error) {
  LoadTrace load_trace;
  if (params.startup_trace) {
    profiling::TraceOptions trace_options;
    trace_options.origin_ns = profiling::trace_now_ns();
    if (!profiling::trace_start(trace_options)) {
      error = invalid("startup_trace: a startup trace is already recording in this process");
      return false;
    }
    load_trace.on = true;
  }
  RenderHost* host = host_of(ctx);
  if (host == nullptr) {
    error = unavailable("this host has no renderer attached");
    return false;
  }
  if ((params.mesh.empty() ? 0 : 1) + (params.scene.empty() ? 0 : 1) +
          (params.session.empty() ? 0 : 1) >
      1) {
    error = invalid("name one of a mesh, a scene file and a session, not two");
    return false;
  }
  // Every path the call names is admitted before anything is opened or a device is asked for
  // (domain/protocol/paths.h; the survey's rows 5-8): the mesh, the scene file and its overlay
  // read, a named derived-data root written, each under the host's roots. Not yet: the paths a
  // scene file or a glTF names inside itself, and a session's records' paths (ADR-0071, "Not
  // built").
  const std::string base = protocol::client_base(ctx, params.session);
  io::Admitted mesh_at;
  io::Admitted scene_at;
  io::Admitted overlay_at;
  io::Admitted ddc_at;
  // A missing file is answered here, as a refused one is, before the other parameters are read:
  // found later, its answer told a path under a root from one outside.
  if ((!params.mesh.empty() &&
       !protocol::admit_existing_path(ctx, "mesh", params.mesh, base, mesh_at, error)) ||
      (!params.scene.empty() &&
       !protocol::admit_existing_path(ctx, "scene", params.scene, base, scene_at, error)) ||
      (!params.overlay.empty() &&
       !protocol::admit_existing_path(ctx, "overlay", params.overlay, base, overlay_at, error)) ||
      (!params.ddc.empty() &&
       !protocol::admit_client_path(ctx, "ddc", params.ddc, base, io::Access::make_directory,
                                    ddc_at, error))) {
    return false;
  }
  if (params.grid_instances > 64) {
    error = invalid("grid_instances must be at most 64");
    return false;
  }
  if (params.grid < 2 || params.grid > 2048) {
    error = invalid("grid must be within 2..2048");
    return false;
  }
  // A page has to be able to hold a cluster or two, and a scene made of millions of pages is a
  // typo rather than a request: the same reason `grid` and `grid_instances` are bounded above.
  if (params.page_bytes != 0 &&
      (params.page_bytes < 4096u || params.page_bytes > 64u * 1024u * 1024u)) {
    error = invalid("page_bytes must be 0 (the default target) or within 4096..67108864");
    return false;
  }
  renderer::RenderRequest request;
  {
    std::string message;
    if (!renderer::read_protocol_settings(params.settings, request, message)) {
      error = invalid(std::move(message));
      return false;
    }
  }
  if (params.ground_time_s.has_value()) {
    if (params.scene.empty()) {
      error = invalid("ground_time_s is a scene file's terrain's; name the scene");
      return false;
    }
    if (!std::isfinite(*params.ground_time_s)) {
      error = invalid("ground_time_s must be a finite number of game seconds");
      return false;
    }
  }
  request.ground_time_s = params.ground_time_s;
  // The streaming switch is the load's question as well as the frame's (below), so it is read off
  // the request before the scene is.
  const renderer::RenderSettings& asked = request.settings;

  // **The device's pipeline cache** (T239; gfx.md, "The pipeline cache"): under the root this load
  // names, else the root its data goes to — the host's own, or for a session with none its
  // document's `out/ddc`, as `load_session` puts it — as engine-view's is under its `--ddc` or the
  // root found above it: the same directory from the same function, so a host and engine-view on
  // one root share one file. It is the process's one device, so the call that opens it decides;
  // `cache: false` on that call opens it with none.
  std::string cache_root;
  if (params.cache) {
    if (!ddc_at.native.empty()) {
      cache_root = ddc_at.native;
    } else {
      protocol::RpcError no_session;
      const protocol::Session* session = params.session.empty() || ctx.sessions == nullptr
                                             ? nullptr
                                             : ctx.sessions->require(params.session, no_session);
      cache_root = protocol::derived_data_root(ctx, session);
    }
  }
  std::string device_error;
  gfx::Device* device = host->device(params.adapter, device_error, cache_root);
  if (device == nullptr) {
    error = unavailable(std::move(device_error));
    return false;
  }
  if (!params.session.empty()) {
    protocol::RenderLoadParams admitted = params;
    admitted.ddc = ddc_at.native;
    return load_session(ctx, *host, admitted, request, *device, out, error);
  }

  // Which procedural scene an empty mesh path builds. An unknown name is refused rather than
  // silently drawing the terrain, because a corpus scene that asked for the atlas fixture and
  // quietly got the heightfield would pass its threshold and guard nothing.
  renderer::Procedural procedural = renderer::Procedural::heightfield;
  if (!params.procedural.empty() && params.procedural != "heightfield") {
    if (params.procedural == "shredded-atlas") {
      procedural = renderer::Procedural::shredded_atlas;
    } else {
      error = invalid("procedural must be \"heightfield\" or \"shredded-atlas\"");
      return false;
    }
  }

  renderer::SceneDesc desc;
  desc.procedural = procedural;
  desc.heightfield_grid = params.grid;
  desc.grid_instances = params.grid_instances;
  desc.ddc = ddc_at.native;
  desc.cache = params.cache;
  // Whether loading keeps a page table at all, and what the heightfield's pages are sized at.
  // `SceneDesc::stream` is the load's question and `RenderSettings::stream` the frame's; the
  // scene's *requested* settings answer both, because a `SceneData` outlives a settings change
  // here and a later call that asks to stream a scene loaded without a table gets streaming
  // turned off with a log line instead of a page table it cannot have.
  desc.stream = asked.stream;
  desc.page_bytes = params.page_bytes;
  std::string load_error;
  std::unique_ptr<renderer::EarlyPipelines> early;
  if (!params.overlay.empty() && params.scene.empty()) {
    error = invalid("an overlay replaces a scene file's meshes; name the scene");
    return false;
  }
  if (!params.scene.empty()) {
    renderer::SceneFileOptions file_options;
    file_options.overlay = overlay_at.native;
    renderer::scene_file_options(request, file_options);
    ENGINE_STARTUP_STAGE_DETAIL("scene file", params.scene);
    if (!io::exists(scene_at.native)) {
      error = protocol::path_not_found("scene", params.scene, io::Access::read);
      return false;
    }
    if (!renderer::read_scene_file(scene_at.native, file_options, desc, load_error)) {
      error = protocol::make_error(protocol::codes::k_io_error, std::move(load_error));
      return false;
    }
    // The file is read and nothing is wrong with it: the grid is, so this answers as the other
    // refusals of `grid_instances` do, and not as `load_scene`'s below, which are the file's.
    if (!renderer::check_instance_grid(desc, load_error)) {
      error = invalid(std::move(load_error));
      return false;
    }
  } else {
    if (!params.mesh.empty() && !io::exists(mesh_at.native)) {
      error = protocol::path_not_found("mesh", params.mesh, io::Access::read);
      return false;
    }
    desc.meshes.push_back(mesh_at.native);  // empty: the procedural heightfield
  }
  (void)profiling::trace_milestone("scene_read");

  // Loaded into a local and resolved before the scene is registered, so a mesh that does not
  // load or a device that cannot draw it leaves no half-built scene behind holding an id.
  renderer::SceneData data;
  {
    ENGINE_STARTUP_STAGE("load scene");
    if (!renderer::load_scene(desc, data, load_error)) {
      error = protocol::make_error(protocol::codes::k_io_error, std::move(load_error));
      return false;
    }
  }
  (void)profiling::trace_milestone("scene_loaded");
  renderer::RenderSettings settings;
  if (std::string message; !renderer::settings_for(request, data, settings, &message)) {
    error = invalid("settings.morph: " + message);
    return false;
  }
  renderer::ResolvedSettings resolved;
  JsonValue pairs;
  if (!resolve_load_settings(settings, *device, data, resolved, pairs, load_error)) {
    error = invalid(std::move(load_error));
    return false;
  }
  const renderer::RenderAvailability availability =
      renderer::check_availability(resolved, device->features());
  if (availability != renderer::RenderAvailability::Ok) {
    error = unavailable(renderer::unavailable_reason(availability, *device));
    return false;
  }
  // R205: the resolve's pipeline starts compiling once every check of the load has passed (a load
  // that fails replies at once, never behind a compile), and the scene's first renderer takes it.
  // The host's upload is lazy, so what it buys here is the compile beside the first call's upload.
  // R381: the scene's own cache file, where the host keeps one a list, before that compile.
  const u64 pipeline_list =
      renderer::scene_pipeline_list_for(*device, desc, asked, gfx::Format::R8G8B8A8Unorm);
  host->use_pipeline_list(pipeline_list);
  if (!params.scene.empty()) {
    early = std::make_unique<renderer::EarlyPipelines>();
    renderer::start_early_resolve(*early, *device, desc, asked, gfx::Format::R8G8B8A8Unorm, {});
  }
  RenderHost::Scene* scene = host->add_scene();
  scene->request = request;
  scene->requested = settings;
  scene->resolved = resolved;
  scene->pair_breakdown = std::move(pairs);
  scene->data = std::move(data);
  scene->early = std::move(early);
  scene->pipeline_list = pipeline_list;
  if (!params.scene.empty()) {
    scene->kind = "scene";
    scene->source = scene_at.portable();
  } else if (!params.mesh.empty()) {
    scene->kind = "mesh";
    scene->source = mesh_at.portable();
  } else {
    scene->kind = "procedural";
    scene->source = procedural == renderer::Procedural::shredded_atlas
                        ? std::string("shredded-atlas")
                        : "heightfield, grid " + std::to_string(params.grid);
  }
  if (params.grid_instances > 1) {
    scene->source += ", " + std::to_string(params.grid_instances) + "x" +
                     std::to_string(params.grid_instances) + " instances";
  }

  fill_scene_info(*scene, *device, out);
  if (load_trace.on) out.startup = load_trace.finish();
  ENGINE_LOG_INFO(log_render, "scene loaded", log::field("scene", scene->id),
                  log::field("clusters", out.clusters), log::field("instances", out.instances),
                  log::field("pairs", out.pairs), log::field("cache", out.mesh_cache));
  return true;
}

// ---- render.capture ----------------------------------------------------------------------------

// The last frame a capture may name (protocol.md, "Two bounds a render call's parameters keep";
// roadmap A70 (4)): with a time-lapse the frames before it are drawn first, every one with the
// host's lock held, so an unbounded `u64` was a call that held the host for as long as it asked.
// The same 100,000 frames a benchmark's `frames` may draw.
constexpr u64 k_max_capture_frame = 100000;

bool render_capture(protocol::Context& ctx, const protocol::RenderCaptureParams& params,
                    protocol::RenderCaptureResult& out, protocol::RpcError& error) {
  // Before the scene is looked up or the renderer asked for anything.
  if (params.frame > k_max_capture_frame) {
    error = invalid("frame must be within 0.." + std::to_string(k_max_capture_frame) +
                    ": a time-lapse draws every frame before it with the host's lock held");
    return false;
  }
  RenderHost* host = host_of(ctx);
  RenderHost::Scene* scene = host != nullptr ? host->find(params.scene) : nullptr;
  if (scene == nullptr) {
    error = missing_scene(host, params.scene);
    return false;
  }
  if (params.width == 0 || params.height == 0 || params.width > 16384 || params.height > 16384) {
    error = invalid("width and height must be within 1..16384");
    return false;
  }
  const bool reference = params.integrator == "reference";
  if (!reference && params.integrator != "realtime") {
    error = invalid("integrator takes realtime or reference; got '" + params.integrator + "'");
    return false;
  }
  renderer::ReferenceSettings reference_settings;
  if (reference) {
    // A path tracer writes no visibility buffer, so there are no ids, no depth and no normals to
    // read back: asking for one is an error with a message rather than a buffer of nothing, the
    // same rule `--raster direct` follows.
    for (const std::string& name : params.channels) {
      if (name != "color") {
        error = invalid("a reference capture has only a color channel; got '" + name + "'");
        return false;
      }
    }
    if (!read_reference(params.reference, params.frame, reference_settings, error)) return false;
  }
  renderer::CaptureChannels channels;
  if (params.channels.empty()) {
    channels.color = true;
  } else {
    channels = renderer::CaptureChannels{
        .color = false, .light = false, .ids = false, .depth = false, .normals = false};
    for (const std::string& name : params.channels) {
      if (name == "color") {
        channels.color = true;
      } else if (name == "ids") {
        channels.ids = true;
      } else if (name == "depth") {
        channels.depth = true;
      } else if (name == "normals") {
        channels.normals = true;
      } else if (name == "depth_m") {
        channels.depth_m = true;
      } else if (name == "position_from_eye") {
        channels.position_from_eye = true;
      } else {
        error = invalid(
            "channels take color, ids, depth, normals, depth_m, or position_from_eye; got '" +
            name + "'");
        return false;
      }
    }
  }
  renderer::RenderRequest request;
  renderer::RenderSettings settings;
  if (!call_request(*scene, params.settings, params.clock, request, settings, error)) return false;
  // The request is read whole before its directory is admitted, so a malformed one is answered as
  // malformed (1004) wherever it would write; still before anything is drawn or written. A kept
  // capture with no directory touches no disk; every other one writes under the roots.
  const bool to_disk = !(params.keep && params.out_dir.empty());
  io::Admitted out_at;
  if (to_disk && !admit_output_dir(ctx, {}, params.out_dir, params.name, out_at, error))
    return false;
  const renderer::Camera camera = camera_of(*scene, params.camera, params.orbit);
  std::string message;
  bool no_device = false;
  if (!host->ensure_renderer(*scene, settings, params.width, params.height, camera, message,
                             no_device)) {
    error = no_device ? unavailable(std::move(message))
                      : protocol::make_error(protocol::codes::k_internal_error, std::move(message));
    return false;
  }

  const renderer::FrameClock clock = renderer::frame_clock(request.clock, scene->data);
  const renderer::FrameDesc frame = renderer::frame_at(clock, camera, params.frame);
  reference_settings.sky_time_s = frame.sky_time_s;
  reference_settings.world_time_s = frame.world_time_s;
  renderer::CapturedFrame shot;
  scene->view->reset_stats();
  // A time-lapse is drawn up to the frame asked for, a sixtieth of a second of its motion a frame,
  // as engine-view's `--frames <frame + 1> --capture` draws it: the frames before the capture, and
  // then one more step of the ground for the capture's own frame.
  if (scene->ground != nullptr && scene->ground->moving()) {
    for (u64 k = 0; k <= params.frame; ++k) {
      step_ground(*scene, camera);
      if (!scene->view->render_offscreen(renderer::frame_at(clock, camera, k), &message)) {
        error = protocol::make_error(protocol::codes::k_internal_error, std::move(message));
        return false;
      }
    }
  }
  step_ground(*scene, camera);
  if (reference) {
    if (!host->ensure_reference(*scene, message, no_device)) {
      error = no_device
                  ? unavailable(std::move(message))
                  : protocol::make_error(protocol::codes::k_internal_error, std::move(message));
      return false;
    }
    renderer::ReferenceFrame picture;
    if (!scene->reference->render(frame.camera, reference_settings, picture, &message)) {
      error = protocol::make_error(protocol::codes::k_internal_error, std::move(message));
      return false;
    }
    // Into the same `CapturedFrame` the real-time path fills, so `write_capture` writes the same
    // file at the same name and a caller comparing the two needs no second code path.
    shot.width = picture.width;
    shot.height = picture.height;
    shot.color = std::move(picture.color);
    shot.eye = frame.camera.position;
    out.integrator = "reference";
    out.samples = picture.samples;
    out.trace_ms = picture.trace_ms;
    out.seconds = picture.seconds;
  } else if (!scene->view->capture(frame, channels, shot, &message)) {
    error = invalid(std::move(message));
    return false;
  }
  renderer::CaptureFiles files;
  // A kept capture with no directory is the listener's alone and touches no disk; every other
  // capture writes its files as it always has.
  if (to_disk) {
    // Every file the capture will write, admitted as a file and not only through its directory:
    // a link or a junction planted at `<name>.png` is refused rather than written through, and
    // `write_capture` replaces each by rename, so a hard link there is replaced, never written
    // through (protocol.md, "The host's file roots", rule 10).
    for (const std::string& file : renderer::capture_file_names(shot, params.name)) {
      io::Admitted admitted;
      if (!protocol::admit_output_file(ctx, "name",
                                       params.out_dir.empty() ? "out://" : params.out_dir, out_at,
                                       file, admitted, error))
        return false;
    }
  }
  if (to_disk && !renderer::write_capture(out_at.native, params.name, shot, files, message)) {
    error = protocol::make_error(protocol::codes::k_io_error, std::move(message));
    return false;
  }
  if (params.keep) {
    Vector<u8> png;
    if (!shot.color.empty() &&
        !image::encode_png(shot.width, shot.height, 4,
                           std::span<const u8>(shot.color.data(), shot.color.size()), png,
                           image::Compression::Fast)) {
      error = protocol::make_error(protocol::codes::k_internal_error, "could not encode the PNG");
      return false;
    }
    // The id buffer as `write_capture` lays it out: little-endian u32, k_id_words a pixel.
    Vector<u8> ids(shot.ids.size() * 4);
    for (u32 i = 0; i < shot.ids.size(); ++i) {
      const u32 v = shot.ids[i];
      ids[i * 4 + 0] = static_cast<u8>(v & 0xffu);
      ids[i * 4 + 1] = static_cast<u8>((v >> 8) & 0xffu);
      ids[i * 4 + 2] = static_cast<u8>((v >> 16) & 0xffu);
      ids[i * 4 + 3] = static_cast<u8>((v >> 24) & 0xffu);
    }
    out.capture = host->keep_capture(shot.width, shot.height, std::move(png), std::move(ids));
    if (!shot.ids.empty() && files.ids.empty())
      out.ids_header = renderer::id_buffer_header(shot, "");
  }
  out.camera = framed_camera(camera);
  if (scene->document != nullptr) {
    for (const Id128 id : scene->document->records)
      out.records.push_back(id);
  }
  out.width = shot.width;
  out.height = shot.height;
  out.covered = shot.covered;
  out.depth_min = shot.depth_min;
  out.depth_max = shot.depth_max;
  out.eye = shot.eye;
  if (!files.color.empty()) out.files.insert_or_assign("color", file_uri(files.color));
  if (!files.ids.empty()) {
    out.files.insert_or_assign("ids", file_uri(files.ids));
    out.files.insert_or_assign("ids_header", file_uri(files.ids_header));
    out.ids_header = renderer::id_buffer_header(shot, io::file_name(files.ids));
  }
  if (!files.depth.empty()) out.files.insert_or_assign("depth", file_uri(files.depth));
  if (!files.normals.empty()) out.files.insert_or_assign("normals", file_uri(files.normals));
  if (!files.depth_m.empty()) {
    out.files.insert_or_assign("depth_m", file_uri(files.depth_m));
    out.files.insert_or_assign("depth_m_header", file_uri(files.depth_m_header));
  }
  if (!files.position_from_eye.empty()) {
    out.files.insert_or_assign("position_from_eye", file_uri(files.position_from_eye));
    out.files.insert_or_assign("position_from_eye_header",
                               file_uri(files.position_from_eye_header));
  }
  // The named parts the ids show (G225; assets.md, "Named parts"): a census by part, and what a
  // client picks a pixel's part by.
  if (!shot.ids.empty()) {
    Vector<renderer::FramePart> parts;
    renderer::frame_parts(*scene->gpu, std::span<const u32>(shot.ids.data(), shot.ids.size()),
                          parts);
    for (const renderer::FramePart& part : parts) {
      renderer::PickedPart picked;
      if (part.clusters.empty() ||
          !renderer::picked_part(*scene->gpu, part.instance, part.clusters[0], picked)) {
        continue;
      }
      protocol::RenderCapturePart entry;
      entry.instance = part.instance;
      entry.part = part.part;
      entry.node = picked.node;
      entry.name = std::string(picked.name);
      entry.extras = std::string(picked.extras);
      entry.pixels = part.pixels;
      for (const u32 c : part.clusters)
        entry.clusters.push_back(c);
      out.parts.push_back(std::move(entry));
    }
  }
  fill_stats(scene->view->stats(), scene->view->views(), out.stats);
  fill_ground(*scene, out.stats);
  return true;
}

// ---- render.benchmark --------------------------------------------------------------------------

// The longest warm-up a benchmark takes (protocol.md, "Two bounds a render call's parameters
// keep"; roadmap A70 (4)): ten minutes, where a card's clocks come up in seconds (engine-view's
// default is 2 s), because the warm-up holds the host's lock; and the flight turns the seconds
// into a count of nanoseconds, which a value that is not finite, or past some 292 years, does not
// fit.
constexpr f64 k_max_warmup_seconds = 600.0;

bool render_benchmark(protocol::Context& ctx, const protocol::RenderBenchmarkParams& params,
                      protocol::RenderBenchmarkResult& out, protocol::RpcError& error) {
  // Before the scene is looked up or the renderer asked for anything.
  if (!std::isfinite(params.warmup_seconds) || params.warmup_seconds < 0.0 ||
      params.warmup_seconds > k_max_warmup_seconds) {
    error = invalid("warmup_seconds must be a number of seconds within 0..600");
    return false;
  }
  io::Admitted camera_path_at;
  if (!params.camera_path.empty() &&
      !protocol::admit_existing_path(ctx, "camera_path", params.camera_path,
                                     protocol::client_base(ctx, {}), camera_path_at, error)) {
    return false;
  }
  RenderHost* host = host_of(ctx);
  RenderHost::Scene* scene = host != nullptr ? host->find(params.scene) : nullptr;
  if (scene == nullptr) {
    error = missing_scene(host, params.scene);
    return false;
  }
  if (params.width == 0 || params.height == 0 || params.width > 16384 || params.height > 16384) {
    error = invalid("width and height must be within 1..16384");
    return false;
  }
  const bool flythrough = !params.camera_path.empty();
  if (!flythrough && (params.frames == 0 || params.frames > 100000)) {
    error = invalid("frames must be within 1..100000");
    return false;
  }
  if (params.path_frames > 100000 || params.repeats == 0 || params.repeats > 100 ||
      params.warmup > 100000) {
    error = invalid(
        "path_frames must be at most 100000, repeats within 1..100, warmup at most "
        "100000");
    return false;
  }
  renderer::CameraPath path;
  if (flythrough) {
    std::string path_error;
    if (!renderer::read_camera_path(camera_path_at.native,
                                    scene->data.terrain.enabled ? &scene->data.terrain : nullptr,
                                    path, path_error)) {
      error =
          protocol::make_error(protocol::codes::k_io_error,
                               protocol::shown_message(std::move(path_error), camera_path_at.native,
                                                       params.camera_path));
      return false;
    }
  }
  renderer::RenderRequest request;
  renderer::RenderSettings settings;
  if (!call_request(*scene, params.settings, params.clock, request, settings, error)) return false;
  // The camera the moving ground is laid out round: the path's first frame, or the still one.
  const u32 path_frames =
      flythrough ? (params.path_frames != 0 ? params.path_frames : path.frame_count()) : 0u;
  const renderer::Camera first = flythrough ? renderer::camera_path_frame(path, 0, path_frames)
                                            : camera_of(*scene, params.camera, params.orbit);
  std::string message;
  bool no_device = false;
  if (!host->ensure_renderer(*scene, settings, params.width, params.height, first, message,
                             no_device)) {
    error = no_device ? unavailable(std::move(message))
                      : protocol::make_error(protocol::codes::k_internal_error, std::move(message));
    return false;
  }
  const renderer::FrameClock clock = renderer::frame_clock(request.clock, scene->data);

  // The same loop engine-view runs, minus the present: the frames stay in flight, because a
  // benchmark that waited for each one would measure the wait. The camera is held still so the
  // LOD cut is the same every frame and the numbers are comparable between runs; the frame
  // number still advances, so the lights orbit and a deformed scene deforms.
  // Around the run, never inside it: the sampler sleeps for its CPU window and spawns a process
  // for the GPU reading, and neither belongs between two timed frames.
  const bench::MachineState machine_start = bench::sample_machine_state(bench::k_sample_window_ms);

  const i64 started = time::monotonic_ns();
  renderer::Flight flight;
  if (flythrough) {
    // The flythrough: the timed pass engine-view --benchmark runs, from the same function, so a
    // number from either host names the same thing (docs/plan/09-testing-profiling.md §9.4).
    renderer::FlightOptions options;
    options.frames = params.path_frames;
    options.repeats = params.repeats;
    options.warmup = params.warmup;
    options.warmup_seconds = params.warmup_seconds;
    options.frames_in_flight = 2;  // SceneRenderer::Desc's default, which ensure_renderer keeps
    renderer::flight_clock(clock, options);
    if (scene->ground != nullptr) {
      options.before_frame = &ground_before_frame;
      options.before_frame_context = scene;
    }
    if (!renderer::fly_camera_path(*scene->view, path, options, flight, &message)) {
      error = protocol::make_error(protocol::codes::k_internal_error, std::move(message));
      return false;
    }
    scene->view->collect_visible();
  } else {
    const renderer::Camera camera = camera_of(*scene, params.camera, params.orbit);
    scene->view->reset_stats();
    u64 last = 0;
    for (u32 i = 0; i < params.frames; ++i) {
      step_ground(*scene, camera);
      const renderer::FrameDesc frame = renderer::frame_at(clock, camera, i);
      scene->view->begin_frame();
      last = scene->view->submit_frame(frame, &message);
      if (last == 0) {
        error = protocol::make_error(protocol::codes::k_internal_error, std::move(message));
        return false;
      }
    }
    scene->view->wait(last);
    scene->view->collect_visible();
  }
  out.seconds = static_cast<f64>(time::monotonic_ns() - started) / 1.0e9;
  scene->view->sample_gpu_memory();  // after the run: what the card looked like while it ran
  const bench::MachineState machine_end = bench::sample_machine_state(bench::k_sample_window_ms);
  out.width = scene->view->width();
  out.height = scene->view->height();
  out.raster = renderer::raster_name(scene->resolved.settings.raster);
  out.shadows = renderer::resolved_shadow_name(scene->resolved);
  fill_stats(scene->view->stats(), scene->view->views(), out.stats);
  fill_ground(*scene, out.stats);
  out.machine_state.start = machine_state_of(machine_start);
  out.machine_state.end = machine_state_of(machine_end);
  if (flythrough) {
    // The summary engine-view ends its .jsonl with, minus the lines: what was measured (the
    // hashes), how (the settings), and the percentiles over the path's frames.
    scene::FlythroughSummary summary;
    summary.format = "engine.flythrough.v1";
    summary.scene = scene->data.name;
    summary.scene_hash = renderer::hash_hex(scene->data.file_hash);
    summary.path = path.name;
    summary.path_hash = renderer::hash_hex(path.hash);
    summary.resolve_diagnose = scene->view->resolve_diagnose();  // R283
    u64 identity = hash_combine(scene->data.file_hash, path.hash);
    for (const renderer::SourceMesh& source : scene->data.sources)
      identity = hash_combine(identity, source.source_hash);
    summary.identity = renderer::hash_hex(identity);
    summary.width = out.width;
    summary.height = out.height;
    summary.views = renderer::view_layout_name(scene->resolved.settings.views);
    summary.raster = out.raster;
    summary.shadows = out.shadows;
    summary.occlusion = scene->resolved.occlusion;
    summary.lod_px = scene->resolved.settings.lod_px;
    summary.stream = scene->resolved.stream;
    summary.page_budget_bytes = scene->resolved.settings.page_budget_bytes;
    summary.instances = scene->data.instances.size();
    summary.pairs = scene->data.pair_count;
    summary.clusters = scene->data.cluster_count();
    summary.frames = flight.frames;
    summary.repeats = params.repeats;
    summary.warmup = params.warmup;
    renderer::summarize_frames(
        std::span<const scene::FrameRecord>(flight.records.data(), flight.records.size()),
        flight.frames, params.repeats, path, summary);
    summary.seconds = flight.seconds;
    summary.wall_ms_per_frame =
        flight.frames > 0
            ? flight.seconds * 1000.0 / (static_cast<f64>(flight.frames) * params.repeats)
            : 0.0;
    summary.gpu_memory_used_mib = scene->view->stats().gpu_memory.used_mib;
    summary.gpu_memory_budget_mib = scene->view->stats().gpu_memory.budget_mib;
    if (const gfx::Device* device = host->open_device(); device != nullptr) {
      summary.device = device->adapter().name;
    }
    renderer::summarize_stats(scene->view->stats(), summary);
    summary.pair_breakdown = scene->gpu->pair_summary();
    renderer::summarize_textures(*scene->gpu, summary.textures);
    renderer::summarize_geometry(*scene->gpu, scene->view->streamer(), summary.geometry.emplace());
    JsonValue machine = JsonValue::object();
    machine.set("start", bench::machine_state_json(machine_start));
    machine.set("end", bench::machine_state_json(machine_end));
    summary.machine_state = std::move(machine);
    summary.quiet =
        bench::is_quiet(bench::worst_of(machine_start, machine_end), bench::QuietThresholds{});
    // The blocks engine-view's flythrough summary ends with, from the same functions: the moving
    // ground's `time_lapse` (null without one) and the `sun`, at the path's last frame — a sky's
    // `sky` block inside it, with the hour and the exposure the last frame was drawn at.
    if (scene->ground != nullptr) {
      summary.time_lapse =
          renderer::time_lapse_summary(scene->ground->motion(), scene->view->stats(), *scene->gpu);
    }
    const u32 last = flight.frames > 0 ? flight.frames - 1 : 0u;
    summary.sun = renderer::sun_summary(
        scene->resolved.settings,
        renderer::SunDayState{clock.sun_rate, clock.sun_rate, 0, clock.sky_offset_at(last),
                              clock.world_rate, clock.world_rate, 0, clock.world_at(last)},
        scene->view->stats());
    out.flythrough = std::move(summary);
  }
  // stdout belongs to the protocol, so the caveat goes to stderr — the same line and the same
  // thresholds the bench harness prints.
  (void)bench::warn_if_busy(bench::worst_of(machine_start, machine_end), bench::QuietThresholds{},
                            stderr);
  return true;
}

// ---- render.compare ----------------------------------------------------------------------------

bool render_compare(protocol::Context& ctx, const protocol::RenderCompareParams& params,
                    protocol::RenderCompareResult& out, protocol::RpcError& error) {
  // Both images read, the heat map written, under the roots (the survey's rows 12-13): a compare
  // is not a way to turn any picture on the disk into a heat map written anywhere.
  const std::string base = protocol::client_base(ctx, {});
  io::Admitted a_at;
  io::Admitted b_at;
  io::Admitted flip_at;
  if (!protocol::admit_client_path(ctx, "a", params.a, base, io::Access::read, a_at, error) ||
      !protocol::admit_client_path(ctx, "b", params.b, base, io::Access::read, b_at, error) ||
      (!params.flip_out.empty() &&
       !protocol::admit_client_path(ctx, "flip_out", params.flip_out, base, io::Access::write,
                                    flip_at, error))) {
    return false;
  }
  image::Image a;
  image::Image b;
  std::string message;
  if (image::read_image(a_at.native, a, 4, &message) != io::Status::Ok) {
    error = protocol::path_not_found("a", params.a, io::Access::read);
    return false;
  }
  if (image::read_image(b_at.native, b, 4, &message) != io::Status::Ok) {
    error = protocol::path_not_found("b", params.b, io::Access::read);
    return false;
  }
  if (a.width != b.width || a.height != b.height) {
    error = invalid("the images are " + std::to_string(a.width) + "x" + std::to_string(a.height) +
                    " and " + std::to_string(b.width) + "x" + std::to_string(b.height) +
                    "; a comparison needs the same size");
    return false;
  }
  image::MetricsOptions options;
  options.pixels_per_degree = params.ppd;
  image::FloatImage weights;
  if (params.weights == "center") {
    image::center_weight_map(a.width, a.height, image::CenterWeightOptions{}, weights);
    options.weights = &weights;
  } else if (params.weights != "none" && !params.weights.empty()) {
    error = invalid("weights take center or none; got '" + params.weights + "'");
    return false;
  }
  if (!(params.ppd > 0.0f)) {
    error = invalid("ppd must be a positive number of pixels per degree");
    return false;
  }
  image::ImageMetrics metrics;
  image::FloatImage error_map;
  const i64 started = time::monotonic_ns();
  if (!image::compare_images(a, b, options, metrics, &error_map, &message)) {
    error = protocol::make_error(protocol::codes::k_internal_error, std::move(message));
    return false;
  }
  out.ms = static_cast<f64>(time::monotonic_ns() - started) / 1.0e6;
  out.width = a.width;
  out.height = a.height;
  // Two identical images have infinite PSNR, and JSON has no infinity: the field is null and
  // `identical` says so, which a reader can tell apart from a very large number that only means
  // "almost identical".
  out.identical = !std::isfinite(metrics.psnr);
  if (!out.identical) out.psnr = static_cast<f64>(metrics.psnr);
  out.ssim = static_cast<f64>(metrics.ssim);
  out.flip_mean = static_cast<f64>(metrics.flip_mean);
  out.flip_p95 = static_cast<f64>(metrics.flip_percentile);
  out.flip_max = static_cast<f64>(metrics.flip_max);
  out.flip_weighted_mean = static_cast<f64>(metrics.flip_weighted_mean);
  if (!params.flip_out.empty()) {
    image::Image heat;
    if (!image::flip_heat_map(error_map, heat)) {
      error =
          protocol::make_error(protocol::codes::k_internal_error, "cannot build the FLIP heat map");
      return false;
    }
    const io::Status status =
        image::write_png(flip_at.native, heat.width, heat.height, heat.channels,
                         std::span<const u8>(heat.pixels.data(), heat.pixels.size()));
    if (status != io::Status::Ok) {
      error = protocol::make_error(protocol::codes::k_io_error, "cannot write " + params.flip_out +
                                                                    ": " + io::status_name(status));
      return false;
    }
    out.flip_image = flip_at.portable();
  }
  return true;
}

// ---- render.evaluate ---------------------------------------------------------------------------

bool render_evaluate(protocol::Context& ctx, const protocol::RenderEvaluateParams& params,
                     protocol::RenderEvaluateResult& out, protocol::RpcError& error) {
  RenderHost* host = host_of(ctx);
  RenderHost::Scene* scene = host != nullptr ? host->find(params.scene) : nullptr;
  if (scene == nullptr) {
    error = missing_scene(host, params.scene);
    return false;
  }
  if (params.width == 0 || params.height == 0 || params.width > 16384 || params.height > 16384) {
    error = invalid("width and height must be within 1..16384");
    return false;
  }
  if (!(params.ppd > 0.0f)) {
    error = invalid("ppd must be a positive number of pixels per degree");
    return false;
  }
  renderer::RenderRequest request;
  renderer::RenderSettings settings;
  if (!call_request(*scene, params.settings, params.clock, request, settings, error)) return false;
  renderer::ReferenceSettings reference_settings;
  if (!read_reference(params.reference, params.frame, reference_settings, error)) return false;
  // Read whole before the directory is admitted, as render.capture is: a malformed request is
  // answered as malformed (1004) wherever it would write.
  io::Admitted out_at;
  if (!admit_output_dir(ctx, {}, params.out_dir, params.name, out_at, error)) return false;
  const renderer::Camera camera = camera_of(*scene, params.camera, params.orbit);

  std::string message;
  bool no_device = false;
  if (!host->ensure_renderer(*scene, settings, params.width, params.height, camera, message,
                             no_device) ||
      !host->ensure_reference(*scene, message, no_device)) {
    error = no_device ? unavailable(std::move(message))
                      : protocol::make_error(protocol::codes::k_internal_error, std::move(message));
    return false;
  }

  const bench::MachineState machine_start = bench::sample_machine_state(bench::k_sample_window_ms);
  // One frame on the clock the call asked for, and the reference at the same time.
  const renderer::FrameDesc frame =
      renderer::frame_at(renderer::frame_clock(request.clock, scene->data), camera, params.frame);
  reference_settings.sky_time_s = frame.sky_time_s;
  reference_settings.world_time_s = frame.world_time_s;
  step_ground(*scene, camera);

  // The real-time picture first. `reset_stats` before it, so the statistics returned are this
  // frame's and not the ones a previous call left in the slot.
  scene->view->reset_stats();
  renderer::CapturedFrame realtime;
  const i64 realtime_started = time::monotonic_ns();
  if (!scene->view->capture(frame, renderer::CaptureChannels{}, realtime, &message)) {
    error = invalid(std::move(message));
    return false;
  }
  out.realtime_seconds = static_cast<f64>(time::monotonic_ns() - realtime_started) / 1.0e9;

  // Then the reference of the **same** frame: one camera, one frame number, one set of lights.
  renderer::ReferenceFrame reference;
  if (!scene->reference->render(frame.camera, reference_settings, reference, &message)) {
    error = protocol::make_error(protocol::codes::k_internal_error, std::move(message));
    return false;
  }
  // And, when asked, the same reference at one bounce. The difference between the two
  // comparisons is the indirect light the real-time path does not have, which is what makes a
  // per-scene threshold explicable instead of arbitrary.
  renderer::ReferenceFrame direct;
  if (params.direct_only) {
    renderer::ReferenceSettings direct_settings = reference_settings;
    direct_settings.max_bounces = 1;
    if (!scene->reference->render(frame.camera, direct_settings, direct, &message)) {
      error = protocol::make_error(protocol::codes::k_internal_error, std::move(message));
      return false;
    }
  }
  const bench::MachineState machine_end = bench::sample_machine_state(bench::k_sample_window_ms);

  image::MetricsOptions options;
  options.pixels_per_degree = params.ppd;
  image::FloatImage weights;
  if (params.weights == "center") {
    image::center_weight_map(realtime.width, realtime.height, image::CenterWeightOptions{},
                             weights);
    options.weights = &weights;
  } else if (params.weights != "none" && !params.weights.empty()) {
    error = invalid("weights take center or none; got '" + params.weights + "'");
    return false;
  }
  const image::Image a = image_of(realtime.width, realtime.height, realtime.color);
  const image::Image b = image_of(reference.width, reference.height, reference.color);
  image::ImageMetrics metrics;
  image::FloatImage error_map;
  const i64 metrics_started = time::monotonic_ns();
  if (!image::compare_images(a, b, options, metrics, &error_map, &message)) {
    error = protocol::make_error(protocol::codes::k_internal_error, std::move(message));
    return false;
  }
  fill_metrics(metrics, out.full);
  image::FloatImage direct_map;
  if (params.direct_only) {
    const image::Image c = image_of(direct.width, direct.height, direct.color);
    image::ImageMetrics direct_metrics;
    if (!image::compare_images(a, c, options, direct_metrics, &direct_map, &message)) {
      error = protocol::make_error(protocol::codes::k_internal_error, std::move(message));
      return false;
    }
    protocol::RenderMetrics filled;
    fill_metrics(direct_metrics, filled);
    out.direct = filled;
  }
  out.metrics_ms = static_cast<f64>(time::monotonic_ns() - metrics_started) / 1.0e6;

  // The files. Everything an agent needs to look at the result by eye is on disk beside the
  // numbers, because a FLIP figure with no heat map says where nothing.
  {
    const io::Status status = io::make_directories(out_at.native);
    if (status != io::Status::Ok) {
      error = protocol::make_error(protocol::codes::k_io_error, "cannot create " + params.out_dir +
                                                                    ": " + io::status_name(status));
      return false;
    }
  }
  auto write = [&](const char* channel, const std::string& suffix, u32 width, u32 height,
                   u32 channels, std::span<const u8> pixels) {
    // The file itself admitted (a link at its name is refused), and written by rename (a hard
    // link there is replaced): the directory's admission says nothing of what is already in it.
    io::Admitted file;
    if (!protocol::admit_output_file(ctx, "name",
                                     params.out_dir.empty() ? "out://" : params.out_dir, out_at,
                                     params.name + suffix, file, error))
      return false;
    const std::string& path = file.native;
    const io::Status status = image::write_png(path, width, height, channels, pixels);
    if (status != io::Status::Ok) {
      error =
          protocol::make_error(protocol::codes::k_io_error, "cannot write " + params.name + suffix +
                                                                ": " + io::status_name(status));
      return false;
    }
    out.files.insert_or_assign(channel, file_uri(path));
    return true;
  };
  image::Image heat;
  if (!write("realtime", ".realtime.png", a.width, a.height, 4,
             std::span<const u8>(a.pixels.data(), a.pixels.size())) ||
      !write("reference", ".reference.png", b.width, b.height, 4,
             std::span<const u8>(b.pixels.data(), b.pixels.size())) ||
      !image::flip_heat_map(error_map, heat) ||
      !write("flip", ".flip.png", heat.width, heat.height, heat.channels,
             std::span<const u8>(heat.pixels.data(), heat.pixels.size()))) {
    if (error.code == 0) {
      error =
          protocol::make_error(protocol::codes::k_internal_error, "cannot build the FLIP heat map");
    }
    return false;
  }
  if (params.direct_only) {
    image::Image direct_heat;
    if (!write("reference_direct", ".reference_direct.png", direct.width, direct.height, 4,
               std::span<const u8>(direct.color.data(), direct.color.size())) ||
        !image::flip_heat_map(direct_map, direct_heat) ||
        !write("flip_direct", ".flip_direct.png", direct_heat.width, direct_heat.height,
               direct_heat.channels,
               std::span<const u8>(direct_heat.pixels.data(), direct_heat.pixels.size()))) {
      if (error.code == 0) {
        error = protocol::make_error(protocol::codes::k_internal_error,
                                     "cannot build the FLIP heat map");
      }
      return false;
    }
  }

  out.width = realtime.width;
  out.height = realtime.height;
  out.samples = reference.samples;
  out.reference_trace_ms = reference.trace_ms;
  out.reference_seconds = reference.seconds + direct.seconds;
  fill_stats(scene->view->stats(), scene->view->views(), out.stats);
  fill_ground(*scene, out.stats);
  out.machine_state.start = machine_state_of(machine_start);
  out.machine_state.end = machine_state_of(machine_end);
  (void)bench::warn_if_busy(bench::worst_of(machine_start, machine_end), bench::QuietThresholds{},
                            stderr);
  return true;
}

// ---- render.unload -----------------------------------------------------------------------------
//
// Everything the host keeps for a scene lives in its `RenderHost::Scene` — the host arrays, the GPU
// scene, the renderer, the reference path tracer — so releasing a scene is taking that one object
// out of the list and letting it go, GPU state first, through the same teardown the host's own
// destructor uses. There is no second cache to clear: engine.budgets reads the list, and the
// derived-data cache on disk is content-addressed and belongs to no scene. The device stays open:
// it is the host's rather than any scene's, and the next render call would only open it again.

bool render_unload(protocol::Context& ctx, const protocol::RenderUnloadParams& params,
                   protocol::RenderUnloadResult& out, protocol::RpcError& error) {
  RenderHost* host = host_of(ctx);
  if (host == nullptr || host->find(params.scene) == nullptr) {
    error = missing_scene(host, params.scene);
    return false;
  }
  // Measured around the release and nowhere near a frame: both are a driver query or a counter
  // read, and the renderer's teardown waits for the device first anyway.
  out.gpu_used_bytes_before = gpu_used_bytes(*host);
  out.host_heap_bytes_before = mem::total_stats().bytes_current;

  std::unique_ptr<RenderHost::Scene> scene = host->take(params.scene);
  out.scene = scene->id;
  out.meshes = scene->data.parts.size();
  out.instances = scene->data.instances.size();
  out.clusters = scene->data.cluster_count();
  out.triangles = scene->data.lod.leaf_triangle_count;
  out.gpu_scene = scene->gpu != nullptr;
  out.reference = scene->reference != nullptr;
  if (scene->gpu != nullptr) {
    out.textures = scene->gpu->textures_built() + scene->gpu->textures_decoded();
    out.texture_bytes = scene->gpu->texture_bytes();
    out.textures_shared = scene->gpu->textures_shared();
    out.texture_bytes_saved = scene->gpu->texture_bytes_saved();
  }
  RenderHost::release(*scene);
  scene.reset();  // the host arrays, last

  out.host_heap_bytes_after = mem::total_stats().bytes_current;
  out.gpu_used_bytes_after = gpu_used_bytes(*host);
  out.scenes_left = static_cast<u32>(host->count());
  ENGINE_LOG_INFO(log_render, "scene unloaded", log::field("scene", out.scene),
                  log::field("gpu_scene", out.gpu_scene),
                  log::field("scenes_left", out.scenes_left),
                  log::field("host_heap_bytes_after", out.host_heap_bytes_after));
  return true;
}

// ---- render.scenes -----------------------------------------------------------------------------

bool render_scenes(protocol::Context& ctx, protocol::RenderScenesResult& out, protocol::RpcError&) {
  out.host_heap_bytes = mem::total_stats().bytes_current;
  RenderHost* host = host_of(ctx);
  if (host == nullptr) return true;
  // A question about the cache waits for the write in flight, so `saved_bytes` is the file's: the
  // one call that waits for it, and never the call whose pipelines grew it (T239).
  host->settle_pipeline_cache();
  for (const std::unique_ptr<RenderHost::Scene>& scene : host->scenes()) {
    protocol::RenderLoadedScene entry;
    entry.scene = scene->id;
    entry.kind = scene->kind;
    entry.source = scene->source;
    entry.meshes = scene->data.parts.size();
    entry.instances = scene->data.instances.size();
    entry.pairs = scene->data.pair_count;
    entry.clusters = scene->data.cluster_count();
    entry.triangles = scene->data.lod.leaf_triangle_count;
    entry.raster = renderer::raster_name(scene->resolved.settings.raster);
    entry.shadows = renderer::resolved_shadow_name(scene->resolved);
    entry.built = scene->gpu != nullptr && scene->view != nullptr;
    entry.reference = scene->reference != nullptr;
    entry.georeference = scene->data.georeference;  // W186: as the file gave it
    if (entry.built) {
      entry.width = scene->view->width();
      entry.height = scene->view->height();
      entry.textures = scene->gpu->textures_built() + scene->gpu->textures_decoded();
      entry.texture_bytes = scene->gpu->texture_bytes();
      entry.rt_bytes = scene->gpu->rt_bytes();
      entry.textures_shared = scene->gpu->textures_shared();
      entry.texture_bytes_saved = scene->gpu->texture_bytes_saved();
    }
    out.scenes.push_back(std::move(entry));
  }
  if (const gfx::Device* device = host->open_device(); device != nullptr) {
    out.adapter = device->adapter().name;
    gfx::MemoryBudget budget;
    if (device->memory_budget(budget) && budget.valid) {
      out.gpu_used_bytes = budget.used_bytes;
      out.gpu_budget_bytes = budget.budget_bytes;
    }
    // The device's pipeline cache and every pipeline it made (T239): the count a client — or a
    // test — holds a warm cache by, from the driver's creation feedback.
    const gfx::PipelineCacheReport& report = device->pipeline_cache();
    protocol::RenderPipelineCache cache;
    cache.enabled = report.enabled;
    cache.loaded = report.loaded;
    cache.loaded_bytes = report.loaded_bytes;
    cache.ignored = report.ignored;
    cache.saved_bytes = report.saved_bytes;
    Vector<gfx::PipelineCreation> creations;
    gfx::pipeline_creations(*device, creations);
    for (const gfx::PipelineCreation& c : creations) {
      protocol::RenderPipelineCreation one;
      one.shader = c.shader;
      one.entry = c.entry;
      one.ms = c.seconds * 1.0e3;
      one.from_cache = c.from_cache;
      cache.from_cache += c.from_cache ? 1u : 0u;
      cache.pipelines.push_back(std::move(one));
    }
    cache.created = static_cast<u32>(creations.size());
    out.pipeline_cache = std::move(cache);
  }
  return true;
}

}  // namespace

RenderHost::~RenderHost() {
  // The write in flight lands first and is recorded, so the device's end writes only what grew
  // past it (T239).
  settle_pipeline_cache();
  // The renderers hold pipelines and the scenes hold buffers; both must go before the device.
  for (const std::unique_ptr<Scene>& scene : scenes_)
    release(*scene);
  scenes_.clear();
  if (device_ready_) device_.destroy();
}

void RenderHost::release(Scene& scene) noexcept {
  scene.reference.reset();  // it holds the renderer and the scene, so it goes first
  // The moving ground's workers stop before anything they hand fields and chunks to goes; the
  // motion holds the GPU scene, so it goes before it, and the sets it holds with it.
  if (scene.ground != nullptr) scene.ground->finish();
  scene.view.reset();  // waits for the device, then its pipelines and screen targets go
  scene.ground.reset();
  scene.gpu.reset();  // the scene's buffers, textures and acceleration structures
}

RenderHost::Scene* RenderHost::find_session(std::string_view session) noexcept {
  for (const std::unique_ptr<Scene>& scene : scenes_) {
    if (scene->document != nullptr && scene->session == session) return scene.get();
  }
  return nullptr;
}

std::string RenderHost::keep_capture(u32 width, u32 height, Vector<u8> png, Vector<u8> ids) {
  KeptCapture& slot = kept_[next_capture_ % k_kept_captures];
  slot.id = "c" + std::to_string(next_capture_++);
  slot.width = width;
  slot.height = height;
  slot.png = std::move(png);
  slot.ids = std::move(ids);
  return slot.id;
}

const RenderHost::KeptCapture* RenderHost::kept_capture(std::string_view id) const noexcept {
  for (const KeptCapture& k : kept_) {
    if (!k.id.empty() && k.id == id) return &k;
  }
  return nullptr;
}

std::unique_ptr<RenderHost::Scene> RenderHost::take(std::string_view id) noexcept {
  for (u32 i = 0; i < scenes_.size(); ++i) {
    if (scenes_[i]->id != id) continue;
    std::unique_ptr<Scene> scene = std::move(scenes_[i]);
    scenes_.erase_at(i);  // in order: render.scenes and engine.budgets list them as loaded
    return scene;
  }
  return nullptr;
}

bool RenderHost::unloaded(std::string_view id) const noexcept {
  constexpr std::string_view k_prefix = "scene";
  if (!id.starts_with(k_prefix) || id.size() == k_prefix.size()) return false;
  u32 n = 0;
  for (const char c : id.substr(k_prefix.size())) {
    if (c < '0' || c > '9' || n > 100000000u) return false;
    n = n * 10 + static_cast<u32>(c - '0');
  }
  if (n == 0 || n >= next_id_) return false;
  for (const std::unique_ptr<Scene>& scene : scenes_) {
    if (scene->id == id) return false;
  }
  return true;
}

gfx::Device* RenderHost::device(u32 adapter, std::string& error, std::string_view cache_root) {
  if (device_ready_) return &device_;
  if (device_failed_) {
    error = device_error_;
    return nullptr;
  }
  gfx::DeviceOptions options;
  options.adapter_index = adapter;  // no surface extensions: this process presents nothing
  options.pipeline_cache_dir = gfx::pipeline_cache_dir(cache_root);
  options.pipeline_cache_by_list = renderer::pipeline_cache_by_list_tunable();  // R381
  // A test's device profile, which only a test's main can give (gfx/test_profile.h; apps.md,
  // "Running as a weaker card"): the host opens the device engine-view opens under the same test,
  // or a case that compares their pictures compares two cards (roadmap R193).
  options.overrides = gfx::test_device_overrides();
  if (!device_.create(options, &device_error_)) {
    device_failed_ = true;
    error = device_error_;
    ENGINE_LOG_WARN(log_render, "no Vulkan device", log::field("error", device_error_));
    return nullptr;
  }
  device_ready_ = true;
  ENGINE_LOG_INFO(log_render, "render device", log::field("adapter", device_.adapter().name),
                  log::field("mesh_shader", device_.features().mesh_shader),
                  log::field("cluster_as", device_.features().cluster_acceleration_structure),
                  log::field("pipeline_cache", device_.pipeline_cache().enabled));
  return &device_;
}

void RenderHost::save_pipeline_cache() noexcept {
  if (!device_ready_) return;
  collect_pipeline_cache();
  const u64 made = gfx::pipeline_creation_count(device_);
  if (made == saved_creations_ || made == failed_creations_) return;
  // One write in flight: a later call, or the device's end, writes what this one would have.
  if (cache_writer_.busy()) return;
  std::string bytes;
  if (!device_.pipeline_cache_data(bytes)) {
    saved_creations_ = made;  // nothing grew (or no cache): nothing to write for this count
    return;
  }
  writing_creations_ = made;
  (void)cache_writer_.start(device_.pipeline_cache().path, std::move(bytes));
}

void RenderHost::collect_pipeline_cache() noexcept {
  gfx::PipelineCacheWriter::Finished done;
  if (!device_ready_ || !cache_writer_.take_finished(done)) return;
  if (done.ok) {
    device_.pipeline_cache_saved(done.bytes);
    saved_creations_ = writing_creations_;
    return;
  }
  // A root this process may not write (read-only, full): remembered for that pipeline count, so
  // the calls after it do not copy the driver's cache and fail again, and said once.
  failed_creations_ = writing_creations_;
  if (!cache_warned_) {
    cache_warned_ = true;
    ENGINE_LOG_WARN(log_render, "pipeline cache not saved; tried again only when pipelines grow",
                    log::field("path", device_.pipeline_cache().path));
  }
}

void RenderHost::settle_pipeline_cache() noexcept {
  cache_writer_.finish();
  collect_pipeline_cache();
}

void RenderHost::use_pipeline_list(u64 list) noexcept {
  if (list == 0 || list == open_list_ || !device_ready_) return;
  // The write in flight is the open list's, and is recorded as that before the list changes.
  settle_pipeline_cache();
  (void)device_.open_pipeline_list(list);
  open_list_ = list;
}

RenderHost::Scene* RenderHost::add_scene() {
  auto scene = std::make_unique<Scene>();
  scene->id = "scene" + std::to_string(next_id_++);
  scenes_.push_back(std::move(scene));
  return scenes_.back().get();
}

RenderHost::Scene* RenderHost::find(std::string_view id) noexcept {
  for (const std::unique_ptr<Scene>& scene : scenes_) {
    if (scene->id == id) return scene.get();
  }
  return nullptr;
}

bool RenderHost::ensure_renderer(Scene& scene, const renderer::RenderSettings& settings, u32 width,
                                 u32 height, const renderer::Camera& first, std::string& error,
                                 bool& unavailable) {
  unavailable = false;
  gfx::Device* dev = device(0, error);
  if (dev == nullptr) {
    unavailable = true;
    return false;
  }
  use_pipeline_list(scene.pipeline_list);  // R381: another scene's may be the open one
  // A ground drawn as terrain levels carries the calls before this one in its motion and its
  // layout, so it is never reused: a call's picture is a function of the call.
  const bool ground_state = scene.ground != nullptr && scene.ground->active();
  // R405: a swap an earlier call asked that the renderer could not put in leaves it drawing other
  // settings than `scene.resolved` and `scene.built` say, so this call rebuilds, as for any change
  // the swap does not make, and what the host reports is what is drawn again.
  const bool swap_failed = scene.view != nullptr && scene.view->settings_swap_failed();
  if (scene.view != nullptr && scene.built == settings && !ground_state && !swap_failed) {
    // Only the frame size changed: the screen-sized targets are the renderer's to recreate, and
    // the scene-sized buffers and the pipelines stay.
    return scene.view->resize(width, height, &error);
  }
  // R405 (renderer.md, "A settings change swapped at a frame's boundary"): a change of the shadow
  // maps alone is asked of the renderer, which makes what the new settings lack on a thread of its
  // own and swaps it in at the call's first frame; the GPU scene, the ground and every other
  // pipeline stay. The call waits for the new pipelines here, between calls, so its frames are
  // the new settings' from the first, as a rebuilt renderer's would be. Anything else, or with
  // `renderer.pipelines.swap` off, is the rebuild below.
  if (scene.view != nullptr && !ground_state && !swap_failed && renderer::pipeline_swap_tunable()) {
    renderer::ResolvedSettings next;
    renderer::resolve_settings(settings, dev->features(), &scene.data, next);
    std::string why;
    if (renderer::check_availability(next, dev->features()) == renderer::RenderAvailability::Ok &&
        renderer::settings_change(scene.resolved, next) == renderer::SettingsChange::swap &&
        scene.view->request_settings(next, &why)) {
      scene.view->finish_settings_swap();
      renderer::copy_map_settings(scene.resolved, next);
      scene.reference.reset();  // it was made beside the settings before
      scene.built = settings;
      return scene.view->resize(width, height, &error);
    }
  }
  // R377 (gfx.md, "Pipelines after the first frame"): a rebuild for new settings is a developer's
  // re-create, counted in `reloaded` like a shader reload, and never as a pipeline made in play.
  std::optional<gfx::PipelineReloadScope> reloading;
  if (scene.view != nullptr && (!(scene.built == settings) || swap_failed)) reloading.emplace();
  scene.reference.reset();
  if (scene.ground != nullptr) scene.ground->finish();
  scene.view.reset();
  scene.ground.reset();
  scene.gpu.reset();
  renderer::resolve_settings(settings, dev->features(), &scene.data, scene.resolved);
  const renderer::RenderAvailability availability =
      renderer::check_availability(scene.resolved, dev->features());
  if (availability != renderer::RenderAvailability::Ok) {
    error = renderer::unavailable_reason(availability, *dev);
    unavailable = true;  // a machine that cannot, not a caller that asked wrongly
    return false;
  }
  // The rings or the world's tiles round the call's first camera, before the GPU scene, which
  // reserves their slots beside its own meshes.
  auto ground = std::make_unique<renderer::MovingGround>();
  if (!ground->prepare(scene.data, scene.resolved, first, &error, false, height)) {
    error = std::string(ground->stage()) + ": " + error;
    return false;
  }
  auto gpu = std::make_unique<renderer::GpuScene>();
  const renderer::ResolvedSettings requested = scene.resolved;
  if (!gpu->create(*dev, scene.data, scene.resolved, &error, ground->level_set())) return false;
  scene.resolved = gpu->resolved();
  auto view = std::make_unique<renderer::SceneRenderer>();
  // `SceneRenderer::Desc::page_source` is left null, so a streamed scene's pages are copied out of
  // the `SceneData` this host keeps rather than read back out of the meshes' containers. That is
  // deliberate and it is not a "not done yet": `renderer::attach_page_source` **releases** the
  // merged host streams as the other half of what it does, and those streams are exactly what this
  // function rebuilds a `GpuScene` from when a later call changes the settings. engine-view can
  // release them because it builds its scene once; a host whose `render.benchmark` may be handed
  // `{"stream":false}` for the scene it just loaded with `{"stream":true}` cannot, because the
  // rebuild would upload buffers that are no longer there. Attaching one here means either
  // refusing that rebuild or re-opening the source against each new `GpuScene`, and neither is
  // worth doing untested — every scene this host can build without a content fixture is the
  // procedural heightfield, which has no container behind it and would be refused a file source
  // anyway. docs/subsystems/protocol.md says so under "Not yet".
  renderer::SceneRenderer::Desc desc;
  desc.width = width;
  desc.height = height;
  desc.offscreen = true;
  // The layout the settings asked for, over the offscreen target. It must be the one
  // `resolve_settings` saw just above, because the scene's per-frame working set is sized by the
  // view count; both come from the same `RenderSettings`, which is what keeps them in step.
  desc.views = renderer::view_set_desc(scene.resolved.settings);
  desc.early = scene.early.get();
  if (!view->create(*dev, *gpu, requested, desc, &error)) return false;
  // The motion from the scene's own time, waiting for its fields as an offscreen engine-view run
  // does, so the frames of a call draw the same pictures however fast the machine evaluates.
  if (!ground->start(*gpu, scene.resolved, true, &error)) {
    error = std::string(ground->stage()) + ": " + error;
    return false;
  }
  scene.gpu = std::move(gpu);
  scene.view = std::move(view);
  scene.ground = std::move(ground);
  scene.reference.reset();  // it holds the renderer that was just replaced
  scene.built = settings;
  return true;
}

bool RenderHost::ensure_reference(Scene& scene, std::string& error, bool& unavailable) {
  unavailable = false;
  if (scene.view == nullptr) {
    error = "the renderer has not been built; call ensure_renderer first";
    return false;
  }
  if (scene.reference != nullptr) return scene.reference->resize(&error);
  gfx::Device* dev = device(0, error);
  if (dev == nullptr) {
    unavailable = true;
    return false;
  }
  std::string why;
  if (!renderer::reference_available(scene.resolved, *dev, &why)) {
    error = std::string(dev->adapter().name) + " " + why;
    unavailable = true;
    return false;
  }
  auto reference = std::make_unique<renderer::ReferenceRenderer>();
  if (!reference->create(*dev, *scene.gpu, *scene.view, {}, &error)) return false;
  scene.reference = std::move(reference);
  return true;
}

namespace {

// Which `render.*` calls leave a file (protocol.md, "What a read may do"): a capture unless it is
// kept in memory with no directory named, a compare that names a heat map.
bool capture_leaves_files(const JsonValue& params) {
  return !(protocol::param_is_true(params, "keep") && !protocol::param_is_named(params, "out_dir"));
}
bool compare_leaves_files(const JsonValue& params) {
  return protocol::param_is_named(params, "flip_out");
}

}  // namespace

// **A call that may make pipelines writes the device's pipeline cache after it** (T239), when it
// made any: a client often ends a host rather than closing it, so a cache written only when the
// device goes would be lost with the process. The write is atomic, as engine-view's at its exit,
// and off the call's path: the driver's bytes are taken here and the writer's thread writes the
// file while the reply goes out (`RenderHost::save_pipeline_cache`).
template <auto Handler, class Params, class Result>
bool saving_pipelines(protocol::Context& ctx, const Params& params, Result& out,
                      protocol::RpcError& error) {
  const bool ok = Handler(ctx, params, out, error);
  if (RenderHost* host = host_of(ctx); host != nullptr) host->save_pipeline_cache();
  return ok;
}

void add_render_methods(protocol::Dispatcher& d) {
  // A read that leaves a file every time: a load may build derived data (the meshes' clusters, the
  // textures, the ground's tile sets) into the derived-data root, which is the caller's choosing
  // whenever `ddc` is named and the cache is cold.
  d.add(protocol::read_leaving_files(
      protocol::method<
          protocol::RenderLoadParams, protocol::RenderSceneInfo,
          &saving_pipelines<&render_load, protocol::RenderLoadParams, protocol::RenderSceneInfo>>(
          "render.load",
          "Load a mesh or a scene file into a GPU scene the session holds; returns its id and "
          "counts. `settings.stream` also keeps the scene's streaming page table, which "
          "`page_bytes` sizes for the procedural heightfield.")));
  d.add(protocol::read_leaving_files(
      protocol::method<protocol::RenderCaptureParams, protocol::RenderCaptureResult,
                       &saving_pipelines<&render_capture, protocol::RenderCaptureParams,
                                         protocol::RenderCaptureResult>>(
          "render.capture",
          "Render one frame of a loaded scene offscreen and write the asked-for channels (color, "
          "ids, depth, normals, depth_m, position_from_eye) as files."),
      &capture_leaves_files));
  d.add(protocol::read_only(protocol::method<
                            protocol::RenderBenchmarkParams, protocol::RenderBenchmarkResult,
                            &saving_pipelines<&render_benchmark, protocol::RenderBenchmarkParams,
                                              protocol::RenderBenchmarkResult>>(
      "render.benchmark",
      "Render a loaded scene for n frames with the camera held still; returns GPU milliseconds "
      "per pass, CPU milliseconds per frame, and the run's geometry residency in stats.stream.")));
  d.add(protocol::read_leaving_files(
      protocol::method<protocol::RenderCompareParams, protocol::RenderCompareResult,
                       &render_compare>(
          "render.compare", "FLIP, PSNR, and SSIM between two images, with an optional heat map."),
      &compare_leaves_files));
  d.add(protocol::read_leaving_files(
      protocol::method<protocol::RenderEvaluateParams, protocol::RenderEvaluateResult,
                       &saving_pipelines<&render_evaluate, protocol::RenderEvaluateParams,
                                         protocol::RenderEvaluateResult>>(
          "render.evaluate",
          "Render one frame of a loaded scene through the real-time path and through the "
          "reference path tracer, compare them, write both pictures and the FLIP heat map, and "
          "return the numbers and the times: plan 04 section 4.8's optimization loop in one "
          "call.")));
  // A write: the host's scenes are every client's, so releasing one by its id ends what another
  // client loaded and is looking at, not only the caller's own handle.
  d.add(protocol::method<protocol::RenderUnloadParams, protocol::RenderUnloadResult,
                         &render_unload>(
      "render.unload",
      "Release a loaded scene: its GPU buffers, textures, acceleration structures, renderer and "
      "host arrays. The id names nothing afterwards; the device stays open for the next load."));
  d.add(protocol::read_only(
      protocol::method_no_params<protocol::RenderProgressResult, &render_progress>(
          "render.progress",
          "Where the process's scene load is: its stage and what runs inside it, stages done over "
          "expected, a fraction that never falls, the milestones reached, bytes read and items "
          "counted; the last load's record once it is done.")));
  d.add(protocol::read_only(protocol::method_no_params<protocol::RenderScenesResult,
                                                       &render_scenes>(
      "render.scenes",
      "The scenes this host holds, in load order: where each came from, its counts, whether its "
      "GPU state is built and at what size, where on the Earth a scene file says it is "
      "(georeference, carried as the file gave it), and what the process uses of the device's "
      "memory.")));
}

}  // namespace engine::host
