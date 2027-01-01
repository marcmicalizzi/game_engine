#pragma once

// The renderer (docs/subsystems/renderer.md, docs/plan/04-renderer.md). One `SceneRenderer`
// owns everything sized by the *screen* and everything that submits work: the shader library
// and the pipelines built from it, the visibility buffer and the Hi-Z pyramid, the frame
// context, the GPU timers, the render graph, and the per-slot parameter blocks. It renders one
// frame at a time into a color image the caller names, which may be a swapchain image
// (engine-view) or an offscreen target the renderer owns (engine-host, the tests, CI).
//
// **There is no window anywhere below this line.** `foundation/window` is not a dependency of
// this module, and the renderer never touches a surface, a swapchain, or a present queue:
// engine-view keeps all four and hands in the acquired image and its two semaphores.
//
// One renderer draws a whole `ViewSet` (systems/renderer/view_set.h, docs/plan/04-renderer.md
// §4.6): N views over one `GpuScene`, each with its own camera, projection, rectangle of the color
// target and quality tier, sharing the scene buffers, the acceleration structures and the
// residency budget. `Desc::views` picks the layout; a frame still names one camera, and the view
// set turns it into N.
//
//     SceneData data; load_scene(desc, data, error);
//     ResolvedSettings resolved; resolve_settings(settings, device.features(), &data, resolved);
//     GpuScene scene; scene.create(device, data, resolved, &error);
//     SceneRenderer renderer; renderer.create(device, scene, resolved, {w, h}, &error);
//     CapturedFrame frame;
//     renderer.capture(orbit_camera(data.center, data.radius, 22.0f, 0), 0, {.ids = true},
//                      frame, &error);

#include <core/base/macros.h>
#include <core/base/types.h>
#include <core/containers/vector.h>
#include <core/json/json_value.h>
#include <core/math/math.h>
#include <domain/gfx/display.h>
#include <domain/gfx/frame.h>
#include <domain/gfx/gpu_timer.h>
#include <domain/gfx/pipeline.h>
#include <domain/gfx/pipeline_runner.h>
#include <domain/gfx/pipeline_swap.h>
#include <domain/gfx/ray_visibility.h>
#include <domain/gfx/render_graph.h>
#include <domain/gfx/resolve_classes.h>
#include <domain/gfx/resources.h>
#include <domain/gfx/rhi.h>
#include <domain/gfx/shader_library.h>
#include <systems/renderer/accumulation_off.h>
#include <systems/renderer/capture.h>
#include <systems/renderer/decals.h>
#include <systems/renderer/exposure.h>
#include <systems/renderer/far_forest_handoff.h>
#include <systems/renderer/fire.h>
#include <systems/renderer/frame_pass.h>
#include <systems/renderer/frame_step.h>
#include <systems/renderer/frame_transfer.h>
#include <systems/renderer/gpu_scene.h>
#include <systems/renderer/lamp_shadow_maps.h>
#include <systems/renderer/lighting.h>
#include <systems/renderer/live_fit.h>
#include <systems/renderer/overlay.h>
#include <systems/renderer/rt_cache_growth.h>
#include <systems/renderer/rt_capacity.h>
#include <systems/renderer/rt_memory_sample.h>
#include <systems/renderer/scene_pipeline_descs.h>
#include <systems/renderer/scene_pipeline_list.h>
#include <systems/renderer/shadow_cascades.h>
#include <systems/renderer/sky.h>
#include <systems/renderer/streaming.h>
#include <systems/renderer/sun_disc.h>
#include <systems/renderer/view_set.h>
#include <systems/renderer/water_eye.h>
#include <systems/renderer/white_balance.h>

#include <memory>
#include <span>
#include <string>

namespace engine::renderer {

struct ResolveClassPlan;  // src/resolve_classes.h: one frame's resolve by pixel class

// One view's share of a frame. The milliseconds are sums over `Stats::timed_frames`, like the
// totals beside them, and `Stats::view_ms` divides. The rectangle and the tier are copied out of
// the `ViewSet` so a summary can say which numbers belong to which monitor.
struct ViewStats {
  u32 x = 0;
  u32 y = 0;
  u32 width = 0;
  u32 height = 0;
  u32 source_width = 0;  // what the rasterizers ran at; wider than `width` for a Panini view
  u32 source_height = 0;
  f32 lod_scale = 1.0f;
  u32 shading_rate = 1;  // stubbed; see ViewQuality
  u32 visible_hw = 0;
  u32 visible_pass2 = 0;
  u32 visible_sw = 0;
  u32 shadow_casters = 0;
  // The casters the horizon kept out of the structures (ResolvedSettings::caster_horizon), one
  // frame late like the rest.
  u32 horizon_casters = 0;  // see Stats::shadow_casters
  u32 triangles_hw = 0;     // see Stats::triangles_hw
  u32 vertex_fallback = 0;  // see Stats::vertex_fallback
  f64 gpu_cull = 0.0;
  f64 gpu_hw = 0.0;
  f64 gpu_sw = 0.0;
  f64 gpu_hiz = 0.0;
  f64 gpu_resolve = 0.0;
  f64 gpu_deform = 0.0;
  f64 gpu_trace = 0.0;

  u32 visible_pairs() const noexcept { return visible_hw + visible_pass2 + visible_sw; }
  // Everything this view cost on its own. The frame's acceleration structure chain is not in it:
  // it is built once from the union of the views' cuts and belongs to no single view.
  f64 gpu_sum() const noexcept {
    return gpu_cull + gpu_hw + gpu_sw + gpu_hiz + gpu_resolve + gpu_deform + gpu_trace;
  }
};

// Every number the JSON summary of a run reports, and every number a benchmark returns. The GPU
// milliseconds are sums over `timed_frames`; `*_ms()` divide.
// What the device's memory looked like when the run was measured, in mebibytes
// (`gfx::MemoryBudget`). `budget_mib` is what the Vulkan driver will let this process use, so
// `device_local_total_mib - budget_mib` is a **lower bound** on the share other processes hold —
// it under-reports a CUDA tenant, which is why the hosts print nvidia-smi's figure beside it in
// their machine_state block. Zero-valued and `valid == false` without VK_EXT_memory_budget.
struct GpuMemory {
  bool valid = false;
  u64 budget_mib = 0;
  u64 used_mib = 0;
  u64 device_local_total_mib = 0;
};

// **Where one frame's CPU time went on the frame's thread**, wall milliseconds by stage
// (docs/subsystems/renderer.md, "What a frame waits for"): `begin_frame` past its wait for the slot
// (the fold of the slot's last frame, its deferred frees, a step of the ray tracing chain's
// capacity), and inside `submit_frame` the streamed world's tables, the terrain's copies and slot
// records (`GpuScene::terrain_prepare`), declaring the passes and writing their parameter blocks,
// the graph's compile, its recording, and the submission (`vkEndCommandBuffer` and the queue
// submit). `slowest_pass` names the pass whose recording took longest (`RenderGraph::pass_cpu_ns`),
// a string literal of the renderer's. A spike in a host's `cpu_ms` is one of these, or the host's
// own work around the frame.
struct FrameCpu {
  f64 wait_ms = 0.0;  // begin_frame's wait for the slot: the GPU's time, not the CPU's
  f64 begin_ms = 0.0;
  f64 tables_ms = 0.0;
  f64 terrain_ms = 0.0;
  f64 passes_ms = 0.0;
  f64 compile_ms = 0.0;
  f64 record_ms = 0.0;
  f64 submit_ms = 0.0;
  const char* slowest_pass = "";
  f64 slowest_pass_ms = 0.0;
  // Inside `begin_ms`: a step of the ray tracing chain's capacity or of the cache's references
  // (`apply_rt_capacity`), its allocation and, when it could not be swapped, its wait for the
  // device (R130). Zero on a frame with no step. `render_offscreen`'s regrowth of a short frame
  // happens between its two attempts, outside any frame's `begin_frame`, and is not counted here.
  f64 resize_ms = 0.0;
  // **`wait_ms` by what the GPU was doing** (W155; renderer.md, "What a slot wait was"), from the
  // awaited frame's two marks on the host's clock (`gfx::GpuTimer::frame_span`): the part of the
  // wait the GPU spent inside that frame (`wait_gpu_ms`), the part before it had started it — the
  // card on something else, or work of ours outside any frame (`wait_before_ms`) — and the part
  // after its last command, until this thread woke (`wait_late_ms`). They sum to `wait_ms`.
  // `wait_split` is false (and the three zero) where the device cannot calibrate its clock or the
  // awaited frame carried no marks.
  bool wait_split = false;
  f64 wait_gpu_ms = 0.0;
  f64 wait_before_ms = 0.0;
  f64 wait_late_ms = 0.0;
  // **Whether the frame's thread stopped, and how** (R228; frame-waits-on-the-card.md): the slot's
  // frame had not completed when the wait began (`wait_blocked`; false, the wait returned at once),
  // and the stops for the whole device this frame's `begin_frame` and submission made
  // (`device_waits`, `gfx::device_waits_on_thread`: zero in the steady state).
  bool wait_blocked = false;
  u32 device_waits = 0;
};

// **The frame on the GPU's own clock** (W155; renderer.md, "What a slot wait was"): its first
// command to its last (`span_ms`, any device), and with a calibrated clock (`calibrated`) when its
// first command ran after the frame was handed to the queue (`queued_ms`), and of that the part
// the GPU had finished our frame before it and still did not start this one (`elsewhere_ms`:
// another process on the card, or work of ours submitted outside the frame).
struct FrameGpu {
  bool valid = false;
  bool calibrated = false;
  f64 span_ms = 0.0;
  f64 queued_ms = 0.0;
  f64 elsewhere_ms = 0.0;
  // R228: from the frame before's last command to this one's first (`idle_ms`: the card on none of
  // our frames, so a run's GPU wall is its spans plus these), and of that the part before this
  // frame had been handed to the queue (`starved_ms`: the card waiting for our thread). Calibrated
  // only.
  f64 idle_ms = 0.0;
  f64 starved_ms = 0.0;
  // R285 (frame-waits-on-the-card.md §9): the frame's first mark on the host's clock
  // (`time::monotonic_ns`; 0 uncalibrated), and every timer zone of the frame in recording order
  // with its start from that mark, so a sample taken on the host's clock falls in a named zone.
  // `zones` is empty unless the renderer was made with `renderer.frame.zones` on. It is a view of
  // the timer's own results, not a copy: valid only until the next `begin_frame` refills them (a
  // record is built from it at once, `frame_record`), so a copy of `Stats::last` kept past that
  // frame must not read it; `destroy` resets the stats, and with them this view, before the timer
  // goes.
  i64 first_ns = 0;
  std::span<const gfx::GpuTimer::Zone> zones;
  // R227: the bytes this frame wrote for the card and copied back from it (frame_transfer.h),
  // `counted` false with `renderer.frame.transfer` off. Good whether or not the span is `valid`;
  // the record carries it only beside one.
  FrameTransferCounts transfer;
  // T448: the timer zones this frame opened and those of them past the timer's room
  // (`TimerStats::capacity`), which nobody timed: `gpu_total` and the buckets are short by them
  // (`gpu_total` not by one nested in another). Good whether or not the span is `valid`. "Lost" and
  // not "dropped", which in a record's `zones_ns` counts zones that were timed and did not fit the
  // record.
  u32 timer_zones = 0;
  u32 timer_zones_lost = 0;
};

// **The GPU timer's room and the most a frame asked of it** (T448; renderer.md, "The timer says
// when it is full"): the zones a frame has room for, and since the renderer was made the most zones
// one frame opened and the most one frame lost. `reset_stats` keeps it, since a census flown after
// the timed pass resets the stats before the summary is written.
struct TimerStats {
  u32 capacity = 0;
  u32 most_zones = 0;
  u32 most_lost = 0;
};

// **The bounce's counts of one frame** (R327; the record's `gi`, docs/experiments/
// frame-waits-on-the-card.md, "The bounce's counts in the record"), in that frame's own
// `FrameStats`: `GiStats`'s words as the frame's slot holds them, and `cache_frame`, the cache's
// frame count after the frame's last step — 0 when the frame ran no bounce, and then nothing was
// read back.
struct FrameGiCounts {
  u32 cache_frame = 0;
  u32 rays = 0;
  u32 samples = 0;
  u32 young = 0;
  u32 dropped = 0;
  u32 cells = 0;
  u32 young_cells = 0;
  u32 evicted = 0;
  u32 expired = 0;
  u32 shell = 0;
  u32 shell_hits = 0;
  u32 shell_near = 0;
  u32 shell_kept = 0;
  u32 let_go = 0;
  u32 followed = 0;
  u32 guided = 0;
  u32 sky_rays = 0;  // R586, `GiStats::sky_rays`; a field of the record's own, `gi_sky_rays`
};

// The world-space cache's counts for a frame (`Stats::gi`; R69 stage 2).
struct GiStats {
  u32 rays = 0;
  u32 samples = 0;
  u32 young = 0;
  u32 dropped = 0;
  u32 cells = 0;
  u32 young_cells = 0;
  u32 evicted = 0;
  u32 expired = 0;
  // Stage 4's samples round the eye: the directions outside the views' frusta traced from the
  // eye, those that met a surface, and those that met one within `gfx::k_gi_shell_near_m`.
  u32 shell = 0;
  u32 shell_hits = 0;
  u32 shell_near = 0;
  // Stage 8: of `shell_hits`, those whose cells were whole and took no bounce this frame.
  u32 shell_kept = 0;
  // R171's fifth leg (`gfx::k_gi_stat_let_go`, `_followed`, `_guided`): face cells whose fold gave
  // up a long history this frame, those folded at today's rate because a coarser cell saw its
  // light moving, and the samples drawn with a trained guide behind them.
  u32 let_go = 0;
  u32 followed = 0;
  u32 guided = 0;
  // R564 (`gfx::k_gi_stat_hits`): the bounces' hits the second pass lit, every view's; counted only
  // under `renderer.gi.split` and 0 without it. `1 - hits / rays` is the share of the frame's rays
  // with no hit to light, the shell's rays from the eye among them. A frame with a pre-roll counts
  // its last step's hits against every step's rays.
  u32 hits = 0;
  // R586 (`gfx::k_gi_stat_sky_rays`): the rays the bounce's hits asked the sky by, over every view
  // in the frame's last step, on top of `rays`; 0 without `renderer.gi.hit_sky_ray`.
  u32 sky_rays = 0;
};

// **The pass list** (T85; renderer.md, "The pass list"): every GPU bucket a frame's record carries,
// once. Each entry is `X(name, top)`. `FrameStats::gpu_<name>` is one frame's milliseconds and
// `Stats::gpu_<name>` the run's sum, both declared from this list; `collect_slot` folds the one
// into the other and works out `unbucketed` by it; and `frame_record` (flythrough.h) writes each
// into `scene::PassMs::<name>`, so a bucket here that the record's schema lacks does not compile,
// and one the schema has that this list lacks fails `flythrough_tests.cpp`. `top` is true for the
// disjoint top level whose sum `gpu_total` less is `gpu_unbucketed`, and false for a share of
// another bucket, the total and the remainder. What each measures:
//   cull, hw, sw, hiz, resolve, deform, trace  every view's zones of those names
//   deform_alloc   the pool's suballocator: one dispatch over every view, so no view's
//   rt             the ray tracing chain: records, ranges, drop, emit, CLAS, BLAS, TLAS, the cache
//   shadow         the cascaded maps' passes, their cull included
//   tables         a streamed world's table copy and pair expansion (`gpu_pair_expand` the latter)
//   terrain_upload a moving terrain's field uploads
//   sky            a sky's passes, every view's; what it adds to the resolve is in `resolve`
//   frame_passes   the frame passes (frame_pass.h) and the encode they end on
//   half_sun       the half-rate sun pass (R126) and the sun pass (R283), every view's, and with
//                  `renderer.water.reflect_pass` the water's reflection beside them (R380): read
//                  that pass by its own zone, "water reflect", never by this bucket
//   gi_trace, gi_fold  the world-space cache's sample pass and fold (R69)
//   resolve_classify   the resolve's classify pass (R151); the per-class draws are in `resolve`
//   motion         the motion pass and the pool's second write (R154)
//   frame_steps    every registered frame step's zone (frame_step.h; R252)
//   clas, blas, clas_cache  shares of `rt`: the cluster structures, the bottom-level build, the
//                  cluster cache's build of the frame's misses, both slot classes' (R268)
//   rt_records, rt_ranges, rt_drop, rt_emit, rt_cache, tlas  the rest of `rt`, zone by zone (R130):
//                  the bucketing, the ranges' scan, the walk a frame past its capacity makes and
//                  the kept instances' scan after it (zero on a frame that did not record them),
//                  the emit pass, the cache's slot passes and the top-level build
//   shadow_cull    the light-view cull's share of `shadow`
//   total          what the timer measured
//   unbucketed     `total` less every top-level bucket: zero when every zone is named (R124, R130)
#define ENGINE_RENDERER_PASS_BUCKETS(X) \
  X(cull, true)                         \
  X(hw, true)                           \
  X(sw, true)                           \
  X(hiz, true)                          \
  X(resolve, true)                      \
  X(deform, true)                       \
  X(deform_alloc, true)                 \
  X(deform_cache, true)                 \
  X(trace, true)                        \
  X(rt, true)                           \
  X(shadow, true)                       \
  X(tables, true)                       \
  X(terrain_upload, true)               \
  X(sky, true)                          \
  X(frame_passes, true)                 \
  X(half_sun, true)                     \
  X(gi_trace, true)                     \
  X(gi_fold, true)                      \
  X(resolve_classify, true)             \
  X(motion, true)                       \
  X(frame_steps, true)                  \
  X(clas, false)                        \
  X(blas, false)                        \
  X(clas_cache, false)                  \
  X(rt_records, false)                  \
  X(rt_ranges, false)                   \
  X(rt_drop, false)                     \
  X(rt_emit, false)                     \
  X(rt_cache, false)                    \
  X(tlas, false)                        \
  X(shadow_cull, false)                 \
  X(total, false)                       \
  X(unbucketed, false)
#define ENGINE_RENDERER_PASS_FIELD(name, top) f64 gpu_##name = 0.0;
// How many entries the list has, for the test that holds it to `scene::PassMs`.
#define ENGINE_RENDERER_PASS_COUNT_ONE(name, top) +1
inline constexpr u32 k_pass_bucket_count =
    0 ENGINE_RENDERER_PASS_BUCKETS(ENGINE_RENDERER_PASS_COUNT_ONE);
#undef ENGINE_RENDERER_PASS_COUNT_ONE

// One frame's numbers, as the renderer folds them in when that frame's slot comes around again
// (`Stats::last`). The sums beside it answer "what does this scene cost on average"; a flythrough
// asks "what did frame 1,412 cost", which a sum cannot answer and a CPU clock must not
// (docs/subsystems/renderer.md, "Scenes, camera paths and flythroughs").
//
// **Which frame it is** is carried rather than inferred, because the fold lags the submission by
// the frames in flight and a caller counting that lag itself would be wrong the first time the
// count changed: `frame` is the frame's own `FrameDesc::frame_index`, and `submission` is its
// place among the frames submitted since the last `reset_stats()`, from 0.
//
// The GPU milliseconds are that frame's zones from `gfx::GpuTimer`, summed over the views; the
// streaming numbers are what changed while it was the latest frame folded in: pages copied into
// the pool and their bytes, pages evicted, requests written, and the pages resident afterwards.
struct FrameStats {
  u64 frame = 0;
  u64 submission = 0;
  bool timed = false;  // the timestamps came back; the milliseconds are zero otherwise
  u32 visible_hw = 0;
  u32 visible_pass2 = 0;
  u32 visible_sw = 0;
  u32 shadow_casters = 0;
  // The casters the horizon kept out of the structures (ResolvedSettings::caster_horizon), one
  // frame late like the rest.
  u32 horizon_casters = 0;  // Stats::shadow_casters: built into the structures, not drawn
  u32 shadow_pairs = 0;     // Stats::shadow_pairs: drawn into the cascaded maps
  // The measurement switches' words this frame drew under (T70): the resolve's stop stage
  // (`resolve_stop_tunable`, 0 the picture) and the sun ray's rule (`ShadowRayRule::index`, 0 the
  // frame as set), from the frame's own index, so an analysis reads them instead of deriving them.
  u32 resolve_stop = 0;
  u32 sun_ray_rule = 0;
  u32 resolve_sweep = 0;  // R316: the terms `resolve_sweep_word` took out of the frame's resolve
  FrameGiCounts gi;       // R327: the bounce's counts of this frame (`cache_frame` 0: none ran)
  // The pixels whose lights' shadow rays stopped at the cap with its bound unmet (R213;
  // `Stats::light_cap_pixels`, the record's `light_cap_pixels`).
  u32 light_cap_pixels = 0;
  // A smooth surface reflects the scene (R71; surface_reflect.h): whether the frame traced, the views
  // whose culls carried the eye's shell for it, and the rays its resolve traced (one frame late).
  bool surface_reflect = false;
  u32 surface_reflect_views = 0;
  u32 surface_reflect_rays = 0;
  // What the accumulation took from its history this frame (R194 leg 2; `AccumulationPass::Census`,
  // the record's `history_*`): zero without it.
  u32 history_pixels = 0;
  u32 history_taken = 0;
  u32 history_trusted = 0;
  u32 history_fresh = 0;
  u32 history_runs = 0;
  bool history_whole = false;
  // The pixels the light's witness took (R272, `Census::witnessed`; not in the frame record, R279).
  u32 history_witnessed = 0;
  // Every pass bucket, `gpu_<name>`, from the pass list above (T85). A frame past its capacity
  // without "ranges drop" takes the one-thread rule inside "ranges".
  ENGINE_RENDERER_PASS_BUCKETS(ENGINE_RENDERER_PASS_FIELD)
  u32 uploads = 0;
  u64 upload_bytes = 0;
  u32 evictions = 0;
  u32 requests = 0;
  u32 pages_resident = 0;
  // Streaming's state after this frame, beside what it did in it: requests queued in the manager
  // and not admitted, page loads outstanding, and pages the **pool** holds, which lags the
  // manager's `pages_resident` by the upload budget and the read latency. A run whose pool stops
  // growing while its queue does not drain is the stall docs/subsystems/renderer.md
  // ("Admission never waits on a read it cannot start") describes.
  u32 pending = 0;
  u32 loads_in_flight = 0;
  u32 pool_pages = 0;
  // The ray tracing chain (Stats::rt_*): what this frame built, what it wanted, and the capacity
  // it was built into. `rt_wanted > rt_built` is a frame that dropped structures.
  u32 rt_built = 0;
  u32 rt_wanted = 0;
  u32 rt_capacity = 0;
  // The capacity the frame was recorded against, which `rt_capacity` — the scene's when the frame
  // was folded — is not once a growth landed between the two (R128). Zero without the chain.
  u32 rt_built_capacity = 0;
  // The cluster cache's part of the frame (RtStats): its references, what it built into the cache
  // (zero once the flight's clusters are resident), and the slots it evicted; the misses it had no
  // slot for and, of those, the ones the frame's own set had no room for either (R444).
  u32 rt_references = 0;
  u32 rt_cache_built = 0;
  u32 rt_cache_evicted = 0;
  u32 rt_cache_overflow = 0;
  u32 rt_cache_unbuilt = 0;
  // The frame's drawn alpha-tested records named the scene's opacity micromaps (R120).
  bool rt_micromaps = false;
  // The water's traced reflection and refraction as this frame was recorded (`Stats::water_*`;
  // R129, S86): what `FrameRecord`'s `water_reflect*` and `water_refract*` carry.
  bool water_reflect = false;
  u32 water_reflect_views = 0;
  f32 water_reflect_level_m = 0.0f;
  bool water_refract = false;
  u32 water_refract_views = 0;
  f32 water_refract_floor_m = 0.0f;
  // The scene this frame culled: its instances and its (instance, cluster) pairs — one cull thread
  // each. Constant for a scene read whole; a streamed world's tiles move both between frames.
  u32 instances = 0;
  u32 pairs = 0;
  // A streamed world's tables (docs/subsystems/renderer.md, "Instances that come and go"): the
  // instance slots this frame copied into the table set it flipped to and the pairs the GPU
  // expanded for them — zero on a frame with no change behind it — and the pairs of its dispatch
  // no instance holds. `gpu_tables` is the copy and the expansion, `gpu_pair_expand` the expansion
  // alone.
  u32 table_slots = 0;
  u32 table_pairs = 0;
  u32 hole_pairs = 0;
  f64 gpu_pair_expand = 0.0;
  // The bytes this frame copied onto the device for the ground and what comes and goes: a moving
  // terrain's evaluated heights (docs/subsystems/renderer.md, "The dunes in time-lapse"), a tile's
  // or an admitted mesh's streams and textures, and of a mesh the room slid (R222) its patched
  // descriptors, not the streams, which the device copies to itself. `gpu_terrain_upload` times
  // all of them.
  u64 terrain_upload_bytes = 0;
  // What the frame passes reported (`Stats::visibility_m`), negative for none.
  f32 visibility_m = -1.0f;
  // What sampled this frame over time (ADR-0064; settings.h): what its record says, and whether
  // its times are a cost (`Reconstruction::native`).
  Reconstruction reconstruction;
  // Where the frame thread's time went while this frame was begun, recorded and submitted.
  FrameCpu cpu;
  // The frame on the GPU's own clock (W155).
  FrameGpu gpu;

  u32 visible_pairs() const noexcept { return visible_hw + visible_pass2 + visible_sw; }
};

// What the sky was (renderer.md, "The sky"; "Exposure"). The calendar and the lights are the last
// frame submitted's, from the CPU; the exposure and the light it was metered from are the GPU's
// sums
// (`gfx::SkyFrame`), read one frame late out of the statistics block like every other count.
struct SkyStats {
  bool active = false;
  f64 time_s = 0.0;            // the game time the sky stood at
  f64 day_of_year = 0.0;       // fractional, 1 at January 1
  f64 hour = 0.0;              // local apparent solar time
  f32 sun_azimuth_deg = 0.0f;  // from +x towards +z, as `--sun` says it
  f32 sun_elevation_deg = 0.0f;
  f32 moon_azimuth_deg = 0.0f;
  f32 moon_elevation_deg = 0.0f;
  f32 moon_lit = 0.0f;          // the illuminated fraction
  f32 moon_illuminance = 0.0f;  // outside the air, sun units
  bool moon_key = false;        // the moon's is the shadow the cascaded maps draw
  f32 ev100 = 0.0f;             // the exposure value the frame was exposed at
  f32 lux = 0.0f;               // the light it was metered from (gfx::SkyFrame::exposure)
  f32 sky_lux = 0.0f;           // the sky's share of it
  f32 exposure = 0.0f;          // display per sun unit of radiance
};

// What a streamed world's changes cost the renderer over a run (docs/subsystems/renderer.md,
// "Instances that come and go"). A change is one `set_dynamic_instances`; its CPU time is the whole
// call, which never waits for the device. `table_frames` counts the frames that flipped to a table
// set behind a change and brought it up to date on the GPU, and the slots, pairs and milliseconds
// are theirs, summed. The block counts are the layout's (`TileLayoutChange`), summed over changes.
struct TileStats {
  u64 changes = 0;
  f64 change_ns = 0.0;
  f64 change_ns_max = 0.0;
  u64 kept = 0;
  u64 rewritten = 0;
  u64 reused = 0;
  u64 appended = 0;
  u64 freed = 0;
  u64 compactions = 0;
  u64 tight =
      0;  // of the compactions, those packed with no slack because the classes passed the cap
  u64 grows = 0;  // changes that made the per-pair buffers again
  // Instance slots the changes wrote, and where the changes' CPU time went
  // (`GpuScene::TileChange`): the blocks compared, the layout, the slots and buffers, what follows
  // the tables, and the rest of `SceneRenderer::set_dynamic_instances` past them (the fires, the
  // chain's first sizing).
  u64 slots_written = 0;
  u64 compared = 0;  // instances compared with what their key held (`GpuScene::TileChange`)
  u64 told = 0;      // instances a caller named as changed since the version held (G202)
  f64 compare_ns = 0.0;
  f64 layout_ns = 0.0;
  f64 write_ns = 0.0;
  f64 after_ns = 0.0;
  // Of those, the ones whose pool, ray tracing chain or trees' tables had to follow
  // (`GpuScene::relayout`), and the wall time they took; swapped in beside the frames in flight
  // since T152, and of them the ones that waited for the device all the same, because it could not
  // hold the chain's new half beside the old (`relayout_waits`).
  u64 relayouts = 0;
  u64 relayout_waits = 0;
  f64 relayout_ns = 0.0;
  // The props' fires placed over the new tail, and the far forest's hand-off — every world tile's
  // far instance parked or stood — of which `GpuScene::place_instances` is `place_ns` (W82: the
  // frame record's `world` names each).
  f64 fires_ns = 0.0;
  f64 far_ns = 0.0;
  f64 place_ns = 0.0;
  u64 table_frames = 0;
  u64 table_slots = 0;
  u64 table_pairs = 0;
  f64 gpu_tables = 0.0;
  f64 gpu_pair_expand = 0.0;
};

// What the ray tracing chain held and did over a run (docs/subsystems/renderer.md, "The ray
// tracing chain's memory"). The per-frame structures are sized by the frames: `capacity` is what
// they hold room for now and `bytes` what the whole chain holds now, `peak_*` the most of either
// in the run, `limit` the budget in clusters. `built` and `wanted` are the last frame's, one frame
// late like the visible counts. `overflow_frames` counts frames that wanted more than the capacity
// held and so dropped whole instances' structures — `dropped_instances` of them lost their drawn
// clusters and `dropped_caster_instances` only their shadow casters, summed over those frames,
// each submitted frame once and only the frames the caller counts (`count_frames`: a flight's
// measured frames, not its warm-up) —
// which is zero on any run whose demand stays under the budget and moves by less than the headroom
// between two resizes.
struct RtStats {
  u32 caster_index_fallbacks = 0;  // settings dropped casters before admitting tiles
  u64 frame_estimate = 0;
  u64 bytes_per_cluster = 0;
  // The budget `limit` was made from, in MiB, and where it came from (R107: the setting, the
  // tunable, or by default the device's rule; `GpuScene::rt_budget_mib`).
  u32 budget_mib = 0;
  RtBudgetSource budget_source = RtBudgetSource::Device;
  u64 geometry_index_max = 0;       // allocated capacity minus one
  u64 geometry_index_required = 0;  // eligible-pair admission bound over every view
  u32 geometry_index_limit = 0;     // device's maximum representable index
  u32 capacity = 0;
  u32 limit = 0;
  u32 union_clusters = 0;  // what the chain would be sized for if it were sized by the scene
  u32 peak_capacity = 0;
  u64 bytes = 0;
  u64 peak_bytes = 0;
  u32 built = 0;
  u32 wanted = 0;
  u32 peak_wanted = 0;
  u32 grows = 0;
  u32 shrinks = 0;
  // **Steps made on the worker** (R152; renderer.md, "A step is made on the worker"): how many of
  // the steps above (and of the references') the frame's thread only took, what the last one cost
  // the worker in milliseconds, and the most one did. And the chunks the frame's set stands in.
  u32 worker_steps = 0;
  f64 worker_step_ms = 0.0;
  f64 peak_worker_step_ms = 0.0;
  // Of the steps asked of the worker, those asked when the device's memory budget had no room for
  // what the step makes beside the old set (R133; renderer.md, "What a step made ahead holds").
  u32 worker_steps_past_budget = 0;
  u32 chunks = 0;
  u64 overflow_frames = 0;
  u64 dropped_instances = 0;
  u64 dropped_caster_instances = 0;
  // **What bound the first frame that dropped anything, and the last** (R143; renderer.md, "The
  // warning names its bound"): `RtBound`'s bits — the frame's own capacity at the budget, or still
  // under it (a growth had not landed), the references' capacity at its ceiling, or under it.
  u32 first_drop_bound = 0;
  u32 last_drop_bound = 0;
  // **The bottom-level build is over what the frame drew** (R143): the structures the last frame's
  // bottom-level build made — the instances that reference anything — the most a frame made, and
  // the instance slots the build was over until then.
  u32 blas_built = 0;
  u32 peak_blas_built = 0;
  u32 instance_slots = 0;
  // What the rigid forms' cluster structures would have reserved at the driver's most for each;
  // packed to the size they are, they hold `static_bytes` (R143).
  u64 static_reserved_bytes = 0;
  // **Static structures for rigid forms** (renderer.md, "Static structures for rigid forms"): the
  // forms whose structures were built once, their clusters and bytes (in `bytes` too), and now —
  // after the last change of the tail — how many instance slots reference one and their pairs,
  // which is what the frame no longer builds per instance. Zero without static forms.
  u32 static_forms = 0;
  u32 static_clusters = 0;
  u64 static_bytes = 0;
  u32 static_instances = 0;
  u64 static_pairs = 0;
  // The last frame's casters the horizon kept out of the structures (Stats::horizon_casters).
  u32 horizon_casters = 0;
  // **The resident cluster structure cache** (renderer.md, "The resident cluster structure cache";
  // R101): the meshes and clusters it keeps, its slots and their bytes (in `bytes` too); the last
  // frame's cached references kept and wanted against the reference capacity and its limit (the
  // `renderer.rt.reference_mib` ceiling over `bytes_per_reference`), the peak wanted, and the
  // policy's resizes; the last frame's misses (keys first drawn, or drawn again after an eviction),
  // what it built into the cache, and the slots occupied after it; over the run, what was built
  // into the cache, the frames that built anything, the misses it had no slot for — which the frame
  // built in its own set since R114, counted in `built` and `wanted` — and of those the ones the
  // frame's set had no room for either, which drew nothing (`cache_unbuilt`), and the slots
  // evicted. All zero without a cache. A cached instance's references that do not fit the
  // reference capacity drop the instance whole, counted with `dropped_instances` as before.
  u32 cache_meshes = 0;
  u32 cache_clusters = 0;
  u32 cache_slots = 0;
  u64 cache_slot_bytes = 0;
  u64 cache_bytes = 0;
  u32 references = 0;
  u32 references_wanted = 0;
  u32 peak_references_wanted = 0;
  u32 reference_capacity = 0;
  u32 reference_limit = 0;
  u64 bytes_per_reference = 0;
  u32 reference_grows = 0;
  u32 reference_shrinks = 0;
  u32 cache_misses = 0;
  u32 cache_built = 0;
  // The last frame's own overflow and unbuilt misses (R444), which `cache_overflow` and
  // `cache_unbuilt` below are the sums of: the fold adds these and reads the words once.
  u32 cache_frame_overflow = 0;
  u32 cache_frame_unbuilt = 0;
  u32 cache_occupied = 0;
  u64 cache_built_total = 0;
  u64 cache_build_frames = 0;
  u64 cache_overflow = 0;
  u64 cache_unbuilt = 0;
  // The frames that had any (R174; renderer.md, "The cache's misses, and the guarantee"): outside
  // the guarantee that two orders of the same placements keep the same set.
  u64 cache_unbuilt_frames = 0;
  u64 cache_evictions = 0;
  // **The cache grown from use** (R268; renderer.md, "The cache grown from use"): the MiB its slots
  // stand under now, and over the run the growths taken and the ones the device had no room for.
  // The last two are zero at the default `renderer.rt.cache_grow_mib`.
  u32 cache_ceiling_mib = 0;
  u32 cache_grows = 0;
  u32 cache_grows_refused = 0;
};

struct Stats {
  u64 frames = 0;         // frames submitted
  u64 timed_frames = 0;   // frames whose timestamps came back
  TimerStats timer;       // the timer's room, and the most a frame opened and lost (T448)
  u32 visible_hw = 0;     // the hardware pass's survivors, one frame late
  u32 visible_pass2 = 0;  // occlusion pass 2's
  u32 visible_sw = 0;     // the software rasterizer's
  // The pairs the cone test kept out of the picture and the frame built into its acceleration
  // structures anyway, so that they cast shadows (ResolvedSettings::casters). Not visible pairs:
  // nothing draws them, and `visible_pairs()` does not count them. One frame late, like the rest.
  u32 shadow_casters = 0;
  // The casters the horizon kept out of the structures (ResolvedSettings::caster_horizon), one
  // frame late like the rest.
  u32 horizon_casters = 0;
  // **The water reflects the scene** (R129; water_reflect.h), the frame last recorded: whether its
  // resolve traced the water's reflection rays, how many views' culls carried the mirrored caster
  // volume, and that volume's plane, metres above the eye (0 without one). The mirrored casters
  // are counted in `shadow_casters` with the rest: the cull does not tell them apart.
  bool water_reflect = false;
  u32 water_reflect_views = 0;
  f32 water_reflect_level_m = 0.0f;
  // **What is under the water** (S86; water_refract.h), the frame last recorded: whether its
  // resolve traced the volume tier's refraction rays, how many views' culls carried the submerged
  // caster volume, and that volume's floor, metres above the eye (0 without one). Its casters too
  // are counted in `shadow_casters`: a frame measures them as the difference with
  // `renderer.water.refract_volume` off.
  bool water_refract = false;
  u32 water_refract_views = 0;
  f32 water_refract_floor_m = 0.0f;
  // **The drawn-only instances by the rasterizer** (R226; `renderer.trace.raster_drawn_only`):
  // whether the frame last recorded left them out of its structures and rasterized them, and the
  // traced frames that asked for it and were traced whole (`drawn_only_refusal`), over the run.
  bool drawn_only = false;
  u64 drawn_only_refused = 0;
  // **The geometry round the eye** (R69 stage 4; eye_shell.h), the frame last recorded: how many
  // views' culls carried the volume round the eye for the world-space cache's rays. Its casters
  // are counted in `shadow_casters` with the rest; a frame measures them as the difference with
  // `renderer.gi.shell_m=0`.
  u32 gi_shell_views = 0;
  // **The cache's pre-roll** (R69 stage 5; gi_preroll.h), the frame last recorded: the sample and
  // fold pairs it recorded before its own because it started cold — the cache's first frame, or
  // one whose eye jumped. 0 on every other frame.
  u32 gi_preroll_steps = 0;
  // The flags the cache's sample pass was last pushed (`gfx::GiStepPush::flags`, `k_gi_step_*`), so
  // a case whose two settings must draw one picture can tell that the setting arrived (R561). The
  // last view's number is in its top byte (`k_gi_step_view_shift`, R564).
  u32 gi_sample_flags = 0;
  // The vertex path's indexed draw, last frame, both hardware passes and every view: the triangles
  // the cut's clusters hold, which is what it draws (three indices each), and how many of those
  // clusters the index budget had no room for, which the fallback drew instead at one vertex
  // invocation per corner of each one's whole capacity (gfx::VertexDrawHeader). Zero on every
  // other draw. One frame late.
  u32 triangles_hw = 0;
  u32 vertex_fallback = 0;
  // The sun's cascaded shadow maps, last frame (ResolvedSettings::csm): the (instance, cluster)
  // pairs every cascade's light-view cull drew into the atlas, summed over the cascades — a pair
  // in two cascades counts twice — and, on the vertex path's indexed draw, the cascade survivors
  // its index budget sent to the capacity draw. Not visible pairs. One frame late.
  u32 shadow_pairs = 0;
  u32 shadow_fallback = 0;
  u32 shadow_pairs_per_cascade[gfx::k_max_shadow_cascades] = {};
  // **Lamps in the maps** (R461; renderer.md, the section of that name): the lamps given a map this
  // frame, the lit spots given none for a cone too wide for one (`k_lamp_map_min_cos`), and the
  // pairs the lamps' runs drew, which `shadow_pairs` and `shadow_fallback` count too, one frame
  // late as they are. All zero with `renderer.shadow.lamp_maps` at 0.
  u32 lamp_maps = 0;
  u32 lamp_maps_too_wide = 0;
  u32 lamp_map_pairs = 0;
  u32 visible_min = ~u32{0};
  u32 visible_max = 0;
  // **The visible list's runs, sized by the frame** (W51-5; renderer.md, "The visible list's runs
  // are sized by the frame"), one frame late: the fullest run of the frame (any view's, any pass,
  // any cascade), the entries each run held room for, and the appends that found their run full,
  // the camera runs' and the cascades' — those pairs were not drawn that frame — with their sum
  // over the run and the frames that had any. Nonzero drops are the one number that says a growth
  // came late. A frame somebody waits for never returns with drops (`render_offscreen` grows the
  // runs and draws again: `run_redraws`, its first attempt's drops still counted in the totals);
  // a frame drawn in flight may, for the frames a growth takes to land. `run_refusals`: lay-outs
  // the device refused, each said once in the log, the frame drawn at the runs it had (W51-5b).
  u32 run_high = 0;
  u32 run_capacity = 0;
  u32 run_drops = 0;
  u32 cascade_run_drops = 0;
  u64 run_drops_total = 0;
  u64 run_drop_frames = 0;
  u64 run_redraws = 0;
  u64 run_refusals = 0;
  // Frames `submit_frame` waited for because they were drawn at runs no frame had sized (W156-2):
  // a tail's first bound, measured once, its redraws in `run_redraws`. A frame drawn in flight
  // hands back drops only past that point, so `run_drop_frames` above `run_redraws` says one did.
  u64 run_measured = 0;
  // **Steps of the runs that waited** (F45; rt_capacity.h, `StepDeferral`): growths or shrinks the
  // policy asked for with no run dropped that waited at least one frame for a frame already
  // allocating or arriving, and of those the ones the window ran out on, taken on a frame that was
  // neither. A frame drawn in flight that dropped while a step waited is in `run_drop_frames`.
  u64 run_deferred = 0;
  u64 run_deferred_late = 0;
  // The deformed-vertex pool's suballocation, one frame late like the visible counts and read the
  // same way — out of a host-visible copy of a device record, never from inside a frame.
  // `deform_overflow_*` is what the budget refused: those (instance, cluster) pairs drew their
  // **rest pose** this frame. Nonzero here is the one number that says the pool is too small.
  u32 deform_vertices = 0;           // pool vertices the frame's cut used
  u32 deform_entries = 0;            // visible entries given a block
  u32 deform_overflow_entries = 0;   // entries the budget had no room for
  u32 deform_overflow_vertices = 0;  // the vertices they would have needed
  u32 deform_peak_vertices = 0;      // the largest `deform_vertices` of the run
  // Every pass bucket, `gpu_<name>`, from the pass list above (T85): the timed frames' sum of
  // `FrameStats::gpu_<name>`. The pool's suballocator (`deform_alloc`) is kept apart from the pool
  // pass it feeds, so E25's "9.4 µs plus 0.9 µs per 1,000 visible clusters" is about the pool pass
  // alone; the cascaded maps' filtering is in `resolve`, where it runs.
  ENGINE_RENDERER_PASS_BUCKETS(ENGINE_RENDERER_PASS_FIELD)
  // `FrameStats::terrain_upload_bytes`, summed over the frames (`gpu_terrain_upload` is the time).
  u64 terrain_upload_bytes = 0;
  SkyStats sky;
  // The eye's adaptation (exposure.h): what the frame last recorded in this slot reached, read when
  // the slot came round. `frames` 0: no adaptation ran.
  ExposureState exposure;
  // What the cache's passes counted in the latest frame folded (R69 stage 2; `gfx::k_gi_stat_*`),
  // read a frame or more late like the sky's sums and not summed: rays traced, stride pixels
  // sampled and those of them whose own cell was young (under `gfx::k_gi_young` samples:
  // `young / samples` is the share of the picture still filling in), inserts a full bucket turned
  // away, cells held after the fold and those of them young, and the cells the fold freed for a
  // full bucket and for their age. Zero with the cache off.
  GiStats gi;
  // **The medium's visibility**, the last recorded frame's: the distance at which the transmittance
  // of the participating medium a frame pass drew falls to 2%, from the field the pass computed on
  // the CPU (systems/volumetrics). Gameplay reads it here, never from the picture (plan 04).
  // Negative when no pass reported one. Not one frame late: the field is the CPU's.
  f32 visibility_m = -1.0f;
  // The last recorded frame's fires (fire.h): how many it burnt, and how many of them it lit by a
  // light of the array (every one since R87, `k_max_fires` at most, in their order).
  u32 fires = 0;
  u32 fire_lights = 0;
  // Its lamps (fire.h, R86): how many it lit (every one, `k_max_lamps` at most), and how many
  // placed props' lamps the tail last handed over found no room past `k_max_lamps`.
  u32 lamp_lights = 0;
  u32 lamps_refused = 0;
  // **Lights by reach** (gfx/light_grid.h; renderer.md, "Lights by reach"; R87): the last
  // recorded frame's grid — its cells, and the set bits over them (a light counted once in each
  // cell its reach touches) — or 0 and 0 when it built none (no light with a reach,
  // `renderer.lights.grid` off, or a grid whose cell at the eye would hold every light; R87's mend,
  // R214) and every pixel walked the whole array.
  u32 light_grid_cells = 0;
  u32 light_grid_refs = 0;
  // **The cap on the shadow rays a pixel traces** (renderer.md; R213), one frame late like the
  // visible counts: the pixels of every view that traced `renderer.shadow.light_rays` rays with
  // lights still untraced whose irradiance was over `renderer.shadow.light_cap_share` of what the
  // traced ones delivered — the pixels whose error the cap does not bound by that share.
  u32 light_cap_pixels = 0;
  // **A smooth surface reflects the scene** (R71; surface_reflect.h), the frame last recorded:
  // whether its resolve traced smooth surfaces' reflections, how many views' culls carried the eye's
  // shell for them (its casters are counted in `shadow_casters`), and the rays the resolve traced,
  // one frame late like the visible counts.
  bool surface_reflect = false;
  u32 surface_reflect_views = 0;
  u32 surface_reflect_rays = 0;
  f64 cpu_ns = 0.0;  // wall time inside submit_frame, summed
  // Sampled by sample_gpu_memory(), not by a frame: it is a driver query and the frame path
  // stays free of them.
  GpuMemory gpu_memory;
  // Geometry residency, folded in with the rest when a frame slot comes around. Zero for a scene
  // that is uploaded whole (`stream.pages_total == 0` is what says so).
  StreamStats stream;
  // The ray tracing chain's memory and what it built. Zero when the frame builds no structures.
  RtStats rt;
  // A streamed world's changes and table updates. Zero for a scene read whole.
  TileStats tiles;
  // The per-view breakdown. `view_count` is 1 for a single view, and `views[0]` then holds the
  // same numbers the totals do.
  u32 view_count = 1;
  ViewStats views[k_max_views];
  // The frame folded in most recently, and how many have been. A caller that records a run frame
  // by frame reads `last` after every `begin_frame()` whose fold moved `folded` on.
  FrameStats last;
  u64 folded = 0;

  u32 visible_pairs() const noexcept { return visible_hw + visible_pass2 + visible_sw; }
  f64 timed() const noexcept { return timed_frames > 0 ? static_cast<f64>(timed_frames) : 1.0; }
  f64 cull_ms() const noexcept { return gpu_cull / timed(); }
  f64 hw_ms() const noexcept { return gpu_hw / timed(); }
  f64 sw_ms() const noexcept { return gpu_sw / timed(); }
  f64 hiz_ms() const noexcept { return gpu_hiz / timed(); }
  f64 resolve_ms() const noexcept { return gpu_resolve / timed(); }
  f64 rt_ms() const noexcept { return gpu_rt / timed(); }
  f64 clas_ms() const noexcept { return gpu_clas / timed(); }
  f64 blas_ms() const noexcept { return gpu_blas / timed(); }
  f64 deform_ms() const noexcept { return gpu_deform / timed(); }
  f64 deform_alloc_ms() const noexcept { return gpu_deform_alloc / timed(); }
  f64 trace_ms() const noexcept { return gpu_trace / timed(); }
  f64 shadow_ms() const noexcept { return gpu_shadow / timed(); }
  f64 shadow_cull_ms() const noexcept { return gpu_shadow_cull / timed(); }
  f64 sky_ms() const noexcept { return gpu_sky / timed(); }
  f64 frame_passes_ms() const noexcept { return gpu_frame_passes / timed(); }
  f64 half_sun_ms() const noexcept { return gpu_half_sun / timed(); }
  f64 motion_ms() const noexcept { return gpu_motion / timed(); }
  f64 resolve_classify_ms() const noexcept { return gpu_resolve_classify / timed(); }
  f64 gi_trace_ms() const noexcept { return gpu_gi_trace / timed(); }
  f64 gi_fold_ms() const noexcept { return gpu_gi_fold / timed(); }
  f64 frame_steps_ms() const noexcept { return gpu_frame_steps / timed(); }
  f64 total_ms() const noexcept { return gpu_total / timed(); }
  // What one view cost a frame, everything but the shared acceleration structure chain.
  f64 view_ms(u32 view) const noexcept {
    return view < view_count ? views[view].gpu_sum() / timed() : 0.0;
  }
  f64 cpu_ms_per_frame() const noexcept {
    return frames > 0 ? cpu_ns / 1.0e6 / static_cast<f64>(frames) : 0.0;
  }
};

// One frame's inputs. `color` of a null image draws into the renderer's own offscreen target.
//
// **`joints` and `instance_joints` are the whole of the animation contract**, and they are plain
// spans on purpose: the renderer must not depend on `systems/animation`, on `domain/ecs`, or on
// flecs, so what crosses the boundary is data and not a system. The caller ticks its world at its
// own fixed step, takes `AnimationSystem::joint_matrices()` — one contiguous span of every
// animated instance's bone matrices — and says where each scene instance's run is. The renderer
// copies the span into the frame's place's region of the joint buffer with one memcpy and points
// each skinned instance's `gfx::DeformDesc::joints` at its run.
//
// An instance whose `InstanceJoints::count` is zero, or that the array does not reach, **draws
// its rest pose**: that is what an instance at animation LOD3 (no pool slot) looks like from
// here, and it is a deliberate choice over marking the instance rigid for the frame, which would
// mean rewriting the instance table — a per-instance upload in the middle of a frame — to save
// a pool write the cut already paid for.
struct FrameDesc {
  Camera camera;
  u64 frame_index = 0;  // drives the light orbit and the deformation phase, as engine-view does
  // **The frame's clocks** (clocks.h; renderer.md, "One world clock, and the day's length"). Both
  // are the caller's and not the frame index's, because the rates they run at can change while
  // they run (engine-view's `[`, `]`, `,` and `.`).
  //
  // `world_time_s`: world seconds — real time scaled by the world rate — the clock every surface
  // and medium that moves reads: the water's waves, the fires' flicker, flames and smoke, the far
  // clouds' drift and the trees' sway. 0 is the world's start.
  f64 world_time_s = 0.0;
  // `sky_time_s`: the sky's game seconds past the scene's epoch (`GpuScene::epoch_s`, its
  // `Terrain.time`): the sky's hour is `epoch_s + sky_time_s` — where the sun, the moon and the
  // stars stand, the sky's light and exposure, and the hour of the wind record the weather reads.
  // 0, the default, is the scene's own hour, which a dune time-lapse never moves. Without a sky the
  // stand-in sun stands this far along its daily arc (lighting.h, "The sun's day"), and 0 is the
  // sun every frame had before the sun had a day, to the bit. It replaces `sun_time_s`, an offset
  // on the ground's *moving* surface time, which it was until 2026-10-20 (roadmap R88): the same
  // number wherever the ground stands still, and the sky's own wherever it does not.
  f64 sky_time_s = 0.0;
  // What the frame asks of a sky's exposure beyond the scene's rule (sky.h): stops added to it, or
  // a fixed exposure value. Nothing without a sky.
  ExposureRequest exposure;
  u32 view_mode = ~u32{0};  // override the settings' view mode; ~0 uses it
  // Override the settings' LOD pixel threshold for this frame; negative uses it. The reference
  // renderer passes 0 to make the frame's cut the *finest* clusters, so the acceleration
  // structures it then traces hold the source geometry rather than the frame's cut
  // (docs/plan/04-renderer.md §4.8). It is per frame and not per renderer because the same
  // renderer draws both pictures of a comparison.
  f32 lod_px = -1.0f;
  // False draws a foliage switch at once even where the settings fade it
  // (`RenderSettings::lod_fade`): the reference tracer's rays have no fade table, so its frames
  // take the cut without the band.
  bool lod_fade = true;
  // Under `render_offscreen`, build every ray tracing structure this frame wants even past the
  // budget, up to the scene's whole union (docs/subsystems/renderer.md, "The ray tracing chain's
  // memory"). The reference renderer sets it: its one real-time frame is the geometry every ray of
  // a converged picture traces, and at `lod_px = 0` that is every leaf in view, which no budget
  // sized for real-time cuts holds. The next ordinary frame shrinks the chain back to the budget.
  bool rt_complete = false;
  gfx::ImageResource color;  // a swapchain image, or null for the renderer's own target
  // `color`'s whole-image view, kept by its owner (a swapchain's), which the frame's attachments
  // use, so that a steady frame makes no view (F34). Required with `color`: a frame naming a target
  // without it is refused. Set both with `set_color`.
  gfx::ImageViewHandle color_view;
  void set_color(const gfx::ImageResource& image, gfx::ImageViewHandle view) noexcept {
    color = image;
    color_view = view;
  }
  gfx::ImageLayout final_layout = gfx::ImageLayout::TransferSrc;
  gfx::SemaphoreHandle wait;                  // the swapchain acquire, for a presented frame
  gfx::SemaphoreHandle signal;                // the swapchain image's render-finished semaphore
  std::span<const anim::JointMatrix> joints;  // every animated instance's, in one span
  std::span<const InstanceJoints> instance_joints;  // parallel to the scene's instances
  // The **pose** morph weights, one per channel of the scene's morph channel array, on exactly
  // the same plain-span contract as the joint matrices: the caller samples a clip's weight tracks
  // (`anim::Clip::sample(time, pose, weights)`) and hands the array over; the renderer copies it
  // into this frame slot and points each deformed instance's pose weights at its mesh's run of
  // it. A span shorter than the scene's channels leaves the rest at zero, and an empty one leaves
  // every pose weight at zero — which is the rest shape, and what a frame that animates nothing
  // passes. The **static** weights are not here: they change rarely, they live on the scene, and
  // that is the whole difference between the two stages.
  std::span<const f32> morph_weights;
  // 2D lists composited onto the colour image after everything else the frame draws (overlay.h,
  // ADR-0054): the tools UI, the game's HUD. On an HDR target they are composited in linear light
  // at paper white before the output encode (renderer.md, "The overlay"). Null draws nothing, which
  // is every frame before the overlay existed. Refused on an HDR target (`Desc::display` other than
  // SDR), where the UI's seam is not built.
  const OverlayDrawData* overlay = nullptr;
  // The host's step since its last frame, seconds: handed to the frame passes (frame_pass.h), which
  // draw nothing from it that depends on a previous frame. Nothing else reads it.
  f64 dt_s = 0.0;
  // What sways the trees this frame: the wind, when the host names one, and the walker's capsule
  // (flora_motion.h, `FrameFlora`; renderer.md, "The flora stage").
  FrameFlora flora{};
  // **The live wind** (W151; gfx.md, "The live wind"): unset, every reader takes the scene's wind
  // or the hand tunables', as before; set — a host's wind keys, a game's `wind_set` — the trees'
  // sway, the grass and every wave-drawing body take this mean, direction and forced gust instead
  // (`FrameFlora::wind_set` still wins for the trees).
  gfx::WindLive wind{};
  // **The frame has no frame before it** (renderer.md, "Sampling over time: the inputs"): a camera
  // cut, a teleport, a load. Its motion is measured from itself and the sub-pixel phase starts
  // again. The host says it, as every reconstruction method requires; nothing reads it in a
  // renderer without `renderer.reconstruction.inputs`.
  bool history_reset = false;
  // **The eye under a body's surface** (W370; water_eye.h): the host's answer at the eye, asked of
  // its water query once a frame. Unset is dry, and the frame draws what it drew.
  EyeWater eye_water{};
};

class EarlyPipelines;
struct ResolveKey;

// R298's count (`renderer.trace.tie_count`): the words of `gfx::k_tie_count_*` added up over the
// views and frames a renderer collected. Every hit takes the second look, so `hits` is how many
// second looks were made.
struct RayTieCounts {
  u64 frames = 0;  // view-frames counted
  u64 hits = 0;
  u64 changed = 0;               // pixels the second look gave to another surface
  u64 changed_same_cluster = 0;  // of them, another triangle of the first hit's own cluster
};

class SceneRenderer {
 public:
  struct Desc {
    u32 width = 1280;
    u32 height = 720;
    // The pipelines' color format. engine-view passes the swapchain's so that the picture is
    // produced exactly as it is presented — 10 bits a channel where its window took a 10-bit
    // swapchain — and the output encode dithers by the format's own code steps (gfx/display.h,
    // ADR-0052), so the picture is quantized once, at the depth the display takes. Offscreen it is
    // the default, which differs from an 8-bit swapchain's only in channel order and so reads back
    // byte for byte the same, and which an 8-bit PNG holds without a second quantization.
    gfx::Format color_format = gfx::Format::R8G8B8A8Unorm;
    // **What the output encode writes into it** (gfx/display.h, renderer.md "HDR output"; E39):
    // the SDR curve (every picture before E39), PQ into BT.2020 — `color_format` then a 10-bit
    // packed one, a window's HDR10 swapchain or `A2B10G10R10Unorm` offscreen — or scRGB's linear
    // light into `R16G16B16A16Sfloat`. `create` refuses an HDR encoding over any other format. The
    // display it is drawn for is the settings' (`display_levels`).
    gfx::DisplayEncoding display = gfx::DisplayEncoding::Sdr;
    u32 frames_in_flight = 2;
    // Create an offscreen color target the renderer owns, for frames that name no image.
    bool offscreen = true;
    // How the target is divided into views (04 §4.6). The default is one view over the whole of
    // it, which is what every caller before multi-view got. The layout has to agree with the one
    // `resolve_settings` saw, because the scene's per-frame working set is sized by the view
    // count; `create` checks and fails rather than overrunning a buffer.
    ViewSetDesc views;
    // A shader manifest to prefer over the embedded SPIR-V; empty looks for
    // `<exe dir>/../shaders/manifest.json` and uses the embedded bytes when there is none.
    std::string shader_manifest;
    // Where a streamed scene's page payloads come from. Null is the in-memory source: the pages
    // are copied out of the `SceneData`, which must still hold its streams. A source built by
    // `attach_page_source` reads them out of the meshes' `.clusters` containers instead, and must
    // outlive the renderer. Ignored for a scene that is not streamed.
    PageSource* page_source = nullptr;
    // The resolve's pipeline started when the scene file was read (early_pipelines.h; R205): taken
    // when its key is this renderer's, waited for and never compiled a second time; null, or
    // another key, and the renderer makes its own. Read inside `create` only.
    EarlyPipelines* early = nullptr;
    // **The frame thread's priority is the host's** (R228; renderer.md, "What a slot wait was"):
    // 0 leaves the thread that begins the frames as its host made it, 1 raises it above normal, 2
    // to the highest. A library does not change its caller's thread unasked: engine-view's frame
    // thread is a render loop of its own, engine-host's is the one that serves every request and
    // engine-editor's pumps the window, so each host says. `renderer.frame.priority`, when named,
    // overrides it either way. What the renderer changes it puts back, the priority the thread had
    // before: on that thread when the frames move to another, and when the renderer goes.
    u8 frame_priority = 0;
    // A test's (T448): the zones the GPU timer holds a frame, 0 the renderer's own sum. No host
    // sets it; `timer_capacity_tests.cpp` makes a timer too small with it.
    u32 timer_zones = 0;
    // A test's (R495): the memory budget the accumulation's question is answered with, in the
    // device's place (accumulation_off.h). No host sets it; whatever its context points at outlives
    // the renderer.
    AccumulationBudgetSource accumulation_budget;
  };

  SceneRenderer() noexcept = default;
  ~SceneRenderer();
  ENGINE_NON_COPYABLE(SceneRenderer);

  // `scene` and `device` must outlive the renderer. False with `error` on a problem; check
  // `check_availability` first, because a device that cannot render at all is not an error the
  // caller should report as one.
  bool create(const gfx::Device& device, GpuScene& scene, const ResolvedSettings& resolved,
              const Desc& desc, std::string* error = nullptr);
  void destroy() noexcept;
  bool valid() const noexcept { return device_ != nullptr; }

  u32 width() const noexcept { return width_; }
  u32 height() const noexcept { return height_; }
  // The views the frame draws, laid out over the color target. Read for the rectangles, the
  // projections and the tiers; `submit_frame` updates the cameras from the frame's own.
  const ViewSet& views() const noexcept { return views_; }
  // The same set, with every projection brought up to `camera` first. A host that has to decide
  // something from **this** frame's frusta before the frame is recorded — which characters are
  // worth animating finely, say — needs them ahead of `submit_frame`, and reading them afterwards
  // would make that decision lag the camera by a frame, which is exactly what shows on a cut.
  // `submit_frame` updates the set again from its own camera, and `update` is a pure function of
  // the camera, so calling this with the camera the frame will carry costs one matrix build per
  // view and changes nothing about the frame.
  const ViewSet& update_views(const Camera& camera) noexcept {
    views_.update(camera);
    views_ahead_ = true;
    return views_;
  }
  const Stats& stats() const noexcept { return stats_; }
  void reset_stats() noexcept;
  // **Every fold as it is made** (T378): called at the end of each fold `begin_frame` makes, with
  // `stats().last` the frame just folded and `stats().folded` already counted. `stats().last` holds
  // one frame, so a caller that lets frames of its own be drawn between the frames it records
  // (engine-view's replay drawing a marker inside its loop: `capture`'s `begin_frame` folds the
  // loop's frame before) takes each fold here, not the last one after. Null, the default, calls
  // nothing; the caller clears it before `context` goes.
  using FoldListener = void (*)(void* context, const SceneRenderer& renderer);
  void set_fold_listener(FoldListener listener, void* context) noexcept {
    fold_listener_ = listener;
    fold_context_ = context;
  }
  // Whether the frames submitted from now on count in the run's ray tracing drop sums
  // (`RtStats::overflow_frames`, `dropped_instances`, `dropped_caster_instances`; default true). A
  // flight turns it off for its warm-up and drain frames, which are drawn and not measured, so the
  // sums cover the frames its records cover (G133: a dozen-frame run reported thousands of frames
  // past the budget, its seconds of warm-up). Every other number folds as before.
  void count_frames(bool counted) noexcept { count_frames_ = counted; }
  // Whether the cull pass leaves out a field pair every part of which the pool pass collapses
  // (default true; G285, renderer.md, "The hand-off by distance"; `gfx::CullParams::field_cut`).
  // Nothing drawn depends on it: the frames recorded from now on draw the same pictures either way,
  // and a test clears it to hold that.
  void field_cut(bool on) noexcept { field_cut_ = on; }
  // The scene the renderer draws, for a host that has to turn a capture's instance slots back into
  // what it handed over (`GpuScene::tail_index`).
  const GpuScene& scene() const noexcept { return *scene_; }
  // Reads the device's memory budget into `stats().gpu_memory`. A caller samples it around a
  // run — create() does it once so a summary always has a figure, and a host that measures
  // calls it again at the end, which is when the contention it reports actually matters.
  void sample_gpu_memory() noexcept;
  // **The device's memory now** (R550; rt_memory_sample.h): the driver's budget and use, the
  // device's heaps and the rest, for a host that shows them. A driver call each time, so a host
  // that draws them asks once in many frames. False before `create`.
  bool device_memory(gfx::MemoryBudget& out) const noexcept;
  // What `stats().last`'s frame sampled as the ray tracing chain stepped, or in between; null when
  // it sampled nothing, and always with `renderer.rt.memory_sample` off.
  const RtMemorySample* rt_memory_sample() const noexcept { return rt_memory_.last(); }
  const ResolvedSettings& settings() const noexcept { return resolved_; }
  // R298's count (`renderer.trace.tie_count`; `gfx::k_tie_count_*`): every view's counters added
  // up over the frames collected since the renderer was made, each also logged as ray tie counters.
  const RayTieCounts& tie_counts() const noexcept { return tie_totals_; }
  // The geometry residency this renderer drives; inactive for a scene uploaded whole. A caller
  // that wants to measure convergence from cold calls `reset_residency()` on it.
  GeometryStreamer& streamer() noexcept { return streamer_; }
  const GeometryStreamer& streamer() const noexcept { return streamer_; }
  gfx::ShaderLibrary& shaders() noexcept { return shaders_; }
  // The renderer's own color target; null when it was created without one.
  const gfx::ImageResource& color_target() const noexcept { return color_; }
  // The format the pipelines draw into (`Desc::color_format`): what the output encode quantizes to
  // and dithers by (gfx/display.h), and what a summary reports as the picture's depth.
  gfx::Format color_format() const noexcept { return desc_.color_format; }
  // What the output encode writes into it (`Desc::display`): SDR, PQ or scRGB.
  gfx::DisplayEncoding display() const noexcept { return desc_.display; }
  // The sun's cascades the last frame was drawn with (`ResolvedSettings::csm`); `count` 0 without
  // maps. The fit is the CPU's (`fit_shadow_cascades`), so this is what the frame used, not a
  // readback.
  const ShadowCascades& shadow_cascades() const noexcept { return cascades_; }
  // The lamps with a map in the frame last recorded (R461); none with the switch off.
  const LampShadowMaps& lamp_shadow_maps() const noexcept { return lamp_maps_; }
  // The scene's sky (sky.h): inactive for a scene that names none. Its buffers are what the
  // reference path tracer reads after a frame has built them.
  const SkyPass& sky() const noexcept { return sky_; }
  // The last frame's sky on the CPU, and the address of the `gfx::SkyParams` block it was drawn
  // with (0 without a sky): valid until that frame's slot is recorded again.
  const FrameSky& frame_sky() const noexcept { return frame_sky_; }
  u64 sky_params_address() const noexcept { return sky_params_address_; }
  // Where the last frame uploaded its fires and then its lamps for the resolve: `Stats::fire_lights`
  // plus `Stats::lamp_lights` lights (`gfx::ResolveLight`) behind its leading lights, the range a
  // traced hit is lit by (R347) and what the reference path tracer lights with (R346). Valid, like
  // the sky's block, until that frame's slot is recorded again.
  u64 frame_lamps_address() const noexcept { return frame_lamps_address_; }
  // R459: whether those lamps throw pictures, so that who reads them is made to read the pictures.
  bool lamp_pictures() const noexcept { return lamp_pictures_; }
  // The scene's decals (R467), which the reference path tracer writes behind its own lights.
  SceneDecals& decals() noexcept { return decals_; }

  // Screen-sized resources for a new size. The GPU must be idle (the renderer waits).
  bool resize(u32 width, u32 height, std::string* error = nullptr);

  // Replaces the scene's tail of instances between frames (`GpuScene::set_dynamic_instances`,
  // docs/subsystems/renderer.md "Instances that come and go"), block by block — a streamed world's
  // tiles, `blocks` covering `tail` in order; none is the whole tail as one block. **It does not
  // wait for the device**: a tile's instances go into its own block on the CPU, and the next frame
  // brings the table set it flips to up to date on the GPU while the frames in flight read the
  // others. Buffers the change outgrew are destroyed when the frames that may read them are done,
  // and when the per-pair buffers were made again the occlusion history starts over, since the
  // flags it would read are undefined. `compact` lays every block out again (counted in
  // `Stats::tiles`, like the compaction a change does on its own). Never between `begin_frame` and
  // `submit_frame`. False, with the scene unchanged unless `error` says it is lost, when the scene
  // refuses the tail.
  bool set_dynamic_instances(std::span<const SceneInstance> tail,
                             std::span<const DynamicBlock> blocks = {},
                             std::string* error = nullptr, bool compact = false);
  bool set_dynamic_instances(std::span<const SceneInstance> tail, std::string* error) {
    return set_dynamic_instances(tail, {}, error);
  }
  // The most blocks a hand-over will name, once after the load (F37,
  // `GpuScene::declare_dynamic_tiles`): a streamed world's caller declares its ring's.
  void declare_dynamic_tiles(u32 tiles) {
    if (scene_ != nullptr) scene_->declare_dynamic_tiles(tiles);
  }
  // **A tile's mesh, admitted and retired between frames** (renderer.md, "Meshes that come and
  // go"; `GpuScene::admit_mesh`, `retire_mesh`): `mesh` is a slot of `scene().mesh_room()`. An
  // admission is staged for the next frame to copy and nothing waits for the device; a tail handed
  // over afterwards may name the mesh. A retirement is the caller's word that no tail instance
  // names it any more. Refused inside a frame.
  bool admit_mesh(u32 mesh, const PlacementMeshData& data, std::string* error = nullptr);
  bool retire_mesh(u32 mesh, std::string* error = nullptr);
  // **A run of free clusters for a mesh the room refused** (R222; renderer.md, "The arena
  // compacts"; `MeshMover::make_run`): `none` inside a frame, and always with
  // `renderer.meshes.compact_clusters` off, where the question only counts the refusal.
  MeshRun make_mesh_run(u32 clusters, u32 materials, u64 reserved_clusters, u64 reserved_materials);
  // **The pipeline queue** (R402; renderer.md, "A tile's mesh waits for its pipelines";
  // ADR-0087 decisions 4 to 6 and 10). With `renderer.pipelines.queue` on (the default since
  // batch 100), read at the load, a
  // scene with a mesh room makes the pipelines a tile's mesh needs and the load did not make on a
  // `gfx::PipelineRunner` of its own: `admit_mesh` holds the mesh (false, `mesh_held` true), the
  // tile goes on drawing what it drew, the set is made off the frame's thread, and `begin_frame`
  // puts it in at a frame's boundary, after which the mesh is admitted as the load's own would
  // be. Off: the mesh draws by its fallback (R378), as before, and nothing here is made.
  bool pipeline_queue_on() const noexcept { return runner_ != nullptr; }
  // True while `mesh` (the same mesh as `data`, by its source) was held by `admit_mesh` and a set
  // is being made — one that covers what it lacks, or any set still alive: the mesh is asked once
  // that set is in. Asked before an admission, so a held mesh costs a commit a comparison and no
  // allocation. False once its pipelines are in, when a new request is due, and when the set
  // before it could not be made and does not cover it (its fallback draws it, R378).
  bool mesh_held(u32 mesh, const PlacementMeshData& data) const noexcept;
  // The resolve's pipeline the next frame draws with: for the cases, to see a set put in.
  gfx::PipelineHandle drawn_resolve_pipeline() const noexcept { return pipelines_.resolve; }
  // Blocks until the queue has nothing pending: for the cases and a host's loading screen, never
  // the frame's thread. Nothing with the queue off.
  void drain_pipeline_queue();
  // The queue's counts, the sets put in and the meshes held: the summary's `load.pipelines.queue`.
  JsonValue pipeline_queue_json() const;

  // **A tile's mesh's texture** (texture.md, "Textures that arrive after the load";
  // `GpuScene::acquire_texture`, `release_texture`): a reference on the built texture of
  // `texture.key`, uploaded without a wait if the scene's table has none — taken before the mesh
  // that names it is admitted, and given back once it is (the mesh holds its own). Refused inside
  // a frame. `texture_resident` may be asked from any thread.
  GpuScene::TextureAdmit acquire_texture(const PlacementTexture& texture,
                                         std::string* why = nullptr);
  void release_texture(u64 key) noexcept;
  bool texture_resident(u64 key) const;
  // **Whether these instances can be drawn exactly now** (W170; texture.md, "Stage 1", item 5):
  // with `renderer.textures.bound` on, false while a texture the load holds by level lacks a level
  // an instance of a tile's mesh can need where it will stand; the level is asked of the reader,
  // and recorded frames bring it in. Asked before a tail that adds the instances is handed over;
  // one handed over without asking is drawn from the levels held until the reader's land. True with
  // the bound off, under a ceiling, and before the first frame.
  bool textures_ready(std::span<const SceneInstance> instances) noexcept;

  // ---- one frame ------------------------------------------------------------------------------
  // Waits for the slot to come free, folds the statistics and timings of the frame that last
  // used it into `stats()`, and makes `acquire_semaphore()` safe to hand to a swapchain.
  void begin_frame();
  gfx::SemaphoreHandle acquire_semaphore() const noexcept { return frames_.acquire_semaphore(); }
  // Records and submits the frame begun by begin_frame(). Returns the timeline value it will
  // signal, or 0 when the frame could not be recorded (`error` says why, and nothing was
  // submitted beyond an empty command buffer). **A frame drawn at runs of the visible list no frame
  // has sized yet** (a tail's first bound, W156-2) is waited for, and drawn again with the runs
  // grown while a run filled, before it is handed back; a presented one's `signal` is then raised
  // by an empty submission behind it, so no frame with a dropped entry reaches a window or a
  // caller.
  u64 submit_frame(const FrameDesc& frame, std::string* error = nullptr);
  // Submits the frame begun by begin_frame() with nothing in it, for a caller whose swapchain
  // could not hand over an image. The slot's semaphores have to be consumed either way.
  void abort_frame();
  // Folds the visible-pair counts of the frame just submitted in, for a caller that waited for
  // it rather than letting the slot come around (engine-view's last frame, before it captures).
  // The GPU timings of that frame are not in yet — a timestamp pool is read when its slot comes
  // around — so this reports what the cull pass counted and nothing else.
  void collect_visible();
  bool wait(u64 value) const noexcept { return frames_.wait(value); }
  void wait_idle() const noexcept { frames_.wait_idle(); }
  u64 completed() const noexcept { return frames_.completed(); }

  // begin_frame, submit_frame into the renderer's own target, and wait. The whole offscreen
  // path in one call, which is what engine-host and the tests use.
  bool render_offscreen(const FrameDesc& frame, std::string* error = nullptr);
  // **The nodes' guard** (R188 stage 1; renderer.md, "Nodes before instances"): live instances
  // found outside their node's sphere and instances checked, summed over every frame the guard ran
  // (`renderer.cull.node_guard`, on in debug builds); false when it never ran. Read after a wait.
  bool cull_node_guard(u32& failures, u32& checked) const noexcept;
  // **The cull's census** (R188 stage 0; docs/experiments/instance-hierarchy.md, "Stages 0 and 2
  // as written"), with `renderer.cull.census` on: what each cull run's node and instance passes
  // tested, kept and appended, summed over the frames read back, by the kind of run — 0 a view's
  // single or first occlusion pass, 1 its second, 2 a cascade's. `nodes_tested` is 0 without the
  // nodes; a second pass that reads the retest list (`renderer.cull.retest`) tests what the first
  // listed. False when no frame was read back. Read after a wait.
  struct CullCensus {
    u64 frames = 0;
    u64 runs[3] = {};
    u64 nodes_tested[3] = {};
    u64 nodes_kept[3] = {};
    u64 instances_tested[3] = {};
    u64 instances_kept[3] = {};
    u64 items[3] = {};
    u64 retest_listed = 0;  // ids the first passes listed for the second, every view
  };
  bool cull_census(CullCensus& out) const noexcept;

  // **The resolve by pixel class** (R151; renderer.md, "The resolve by pixel class"). The classes
  // the last recorded frame's resolve drew, as a mask of `gfx::ResolveClass` bits (0: the one
  // fullscreen draw), and those of them it drew with the module that has no water in it.
  u32 resolve_classes_drawn() const noexcept { return resolve_classes_drawn_; }
  u32 resolve_classes_plain() const noexcept { return resolve_classes_plain_; }
  // R287: the classes with a pipeline of their own for the frame's target
  // (`renderer.resolve.class_fold`, made with the renderer), a gfx::ResolveClass bit each.
  u32 resolve_classes_folded() const noexcept;
  // R373: of them, the classes whose pipeline is their own module's
  // (`renderer.resolve.class_module`, made with the renderer): 0 with the switch off.
  u32 resolve_classes_own_module() const noexcept { return resolve_classes_own_module_; }
  // How many pixels of the target the last frame's classify pass gave each class, read back from
  // its depth image (a blocking copy: a test's and a measurement's, never a frame's). False when
  // the last frame drew no classes. `unclassed` counts pixels holding no class's depth: none, in a
  // frame whose views cover the target.
  // `quads` counts the 2x2 quads of the target holding at least one pixel of each class — what a
  // class's draw runs — of `quads_total`, and `quads_mixed` those holding more than one class.
  struct ResolveClassCensus {
    u64 pixels[gfx::k_resolve_classes] = {};
    u64 unclassed = 0;
    u64 quads[gfx::k_resolve_classes] = {};
    u64 quads_total = 0;
    u64 quads_mixed = 0;
  };
  bool resolve_class_census(ResolveClassCensus& out, std::string* error = nullptr);

  // Renders and reads back every channel of `channels`. `normals` costs a second frame, because
  // the normal is what the resolve reconstructs and only the resolve knows it; `ids` and
  // `depth` come out of the visibility buffer of the first, which `--raster direct` does not
  // write — asking for either there is an error rather than a buffer of nothing.
  bool capture(const FrameDesc& frame, const CaptureChannels& channels, CapturedFrame& out,
               std::string* error = nullptr);

  // **The ids of the frame last submitted, without drawing another** (renderer.md, "Picking"):
  // waits for the device, then reads the visibility buffer that frame wrote and decodes it as
  // `capture` does — `ids` and `depth` only, since a presented frame's colour belongs to the
  // swapchain. What a window's click is answered from, where `capture` would need a target of the
  // renderer's own; offscreen it reads what the last `render_offscreen` or `capture` drew. False,
  // with `error`, before any frame, under `--raster direct`, or for any other channel.
  // **The colour and the light too** (T378), and the motion beside them, when the last frame drew
  // into the renderer's own target at `TransferSrc` (an offscreen frame, as engine-view's replay
  // draws them): that frame's picture as `capture` would read it after drawing it, with no frame
  // drawn — which is how a replay's marker and `--capture-every` read their frame without feeding
  // the history a second draw. The normals are never read: they are a frame of their own.
  // **`depth_m` and `position_from_eye`** (T242) as `ids` and `depth`, but refused once
  // `update_views` or a resize has moved the views past the frame: a depth is metres only through
  // the projection it was drawn with.
  bool read_last_frame(const CaptureChannels& channels, CapturedFrame& out,
                       std::string* error = nullptr);

  // **Moves loaded instances** (renderer.md, "Moving an instance"): instance `indices[i]` is placed
  // as `placements[i]` places it — the mesh's fit, then the transform, at `origin` — keeping its
  // mesh, its pairs, its material base and its deformation. **It waits for nothing**: the next
  // frame draws them where they now stand, and the frames in flight where they stood. In a scene
  // read whole the changed entries ride the next frame's record upload, a copy into the one
  // instance table that the render graph orders after every frame in flight and before every pass
  // that reads the table (the cull pass, the rasterizers, the resolve, the top-level structure's
  // records); until 2026-10-22 it waited for the device and wrote them at once. In a dynamic scene
  // they ride the next frame's flip to a table set no frame in flight reads, as a tail's change
  // does
  // ("Instances that come and go"). The scene's bounds are the load's. Refused, with nothing
  // moved, for an index past the scene's instances, a dynamic scene's tail slot (the tail is
  // `set_dynamic_instances`'), or a placement naming another mesh. Never between `begin_frame` and
  // `submit_frame`.
  bool move_instances(std::span<const u32> indices, std::span<const SceneInstance> placements,
                      std::string* error = nullptr);

  // **One loaded instance's static morph weights** (renderer.md, "Morphed instances"; roadmap P52):
  // `weights[c]` for channel c of the instance's mesh, the rest at 0 — the shape it keeps, beside
  // the scene's `RenderSettings::morph_static_weights` that every instance of a mesh shares. The
  // next frame rebuilds that instance's static shape cache (one dispatch over its mesh) and the
  // frames after it pay nothing; its cull padding is priced from the new weights. Refused, with
  // nothing written, for an instance with no morph channels or more weights than it has. Never
  // between `begin_frame` and `submit_frame`.
  bool set_instance_morph_weights(u32 instance, std::span<const f32> weights,
                                  std::string* error = nullptr);

  // The far forest's hand-off (renderer.md, "The far forest"): which far tiles are drawn now.
  const FarForestHandOff& far_forest() const noexcept { return far_forest_; }

  // **What samples this renderer's frames over time** (ADR-0064; settings.h, `Reconstruction`): the
  // block every frame's statistics carry. Its `native()` says whether a frame's times are a cost.
  Reconstruction reconstruction() const noexcept;
  // R283 (docs/experiments/resolve-in-passes.md): the word of `gfx::k_spec_resolve_diagnose` the
  // resolve's pipelines were made with, 0 for every real picture; a flight's summary and a
  // capture's report name it, since a measurement bit (`k_resolve_diagnose_measure`) draws a wrong
  // picture by design. The sun pass's bit draws the same picture (renderer.md, "Shadows").
  u32 resolve_diagnose() const noexcept { return resolve_diagnose_; }
  // R464: a lamp the frame lights casts no shadow (`SceneLightBits::unshadowed`), which the
  // reference path tracer's pipeline is made by too (reference.cpp).
  bool unshadowed_lamps() const noexcept { return unshadowed_lamps_; }
  // Whether the sun pass's pipeline was made, which a frame that shades then records (R283).
  bool sun_pass_built() const noexcept { return pipelines_.sun_pass.pipeline.valid(); }
  // **The sun's ray on alternating pixels** (R162; src/sun_alternate.h): the device bytes it keeps,
  // zero without `renderer.shadow.sun_alternate`; the bits the last submitted frame wrote — each
  // view's plane of the pixels whose own ray was asked, then of those it was blocked for — or null;
  // and whether that frame could take answers from the one before it. For a test and a report.
  u64 sun_alternate_bytes() const noexcept;
  const gfx::BufferResource* sun_alternate_history() const noexcept;
  bool sun_alternate_carries() const noexcept;
  // Whether the edge filter ran in the frame last begun (R478), not whether its setting is on: a
  // debug view and a Panini one are not filtered. For a caller that reads the picture back itself.
  bool edge_filtered() const noexcept;
  // Whether the water's reflection is a pass of its own in this renderer (R380): the switch as its
  // creation read it, where nothing refused it, and the pass's pipeline made.
  bool water_reflect_pass_built() const noexcept {
    return water_reflect_pass_ && pipelines_.water_reflect.pipeline.valid();
  }
  // **The eye's adaptation as the last submitted frame left it** (exposure.h): waits for the
  // device. False when adaptation is off in this renderer.
  bool exposure_state(ExposureState& out);
  // **The white balance as the last submitted frame left it** (white_balance.h; R391): its matrix,
  // its source white and, for `sky`, the sky sums it read. Waits for the device. False when
  // neither the run nor the scene named a white at this renderer's load.
  bool white_balance_state(WhiteBalanceBlock& out);
  // **The scene's white, moved in play** (R400; renderer.md, "White balance"): the frames submitted
  // from now on are balanced to `white` at `degree` in [0, 1], `Off` included; between
  // `begin_frame` and `submit_frame` it moves the frame begun. Makes nothing and waits for nothing,
  // so a host may say it every frame. False, and nothing moved, where the scene
  // named no white (nothing was made to balance with) or the run named one (`ResolvedSettings::
  // white_by_scene`), and for a degree out of its range.
  bool move_white(gfx::DisplayWhite white, f32 degree) noexcept;
  // The next frame has no frame before it (`FrameDesc::history_reset`, for a host that knows before
  // it has a frame to say it on). Nothing without `renderer.reconstruction.inputs`.
  void reset_history() noexcept;
  // The device bytes sampling over time's inputs keep (the motion buffer, last frame's visibility
  // buffer, the second pool, the blocks): zero without them.
  u64 motion_bytes() const noexcept;
  // The second pool, last frame's shapes, or null without the inputs (R295's case reads it back).
  const gfx::BufferResource* motion_pool() const noexcept;
  // The device bytes the engine's own accumulation keeps beside them (its two images and its
  // blocks; renderer.md, "Sampling over time: the accumulation"): zero without it. The linear
  // image and the encode it draws through are the frame passes'.
  u64 accumulation_bytes() const noexcept;
  // **Why the accumulation is off** (accumulation_off.h; renderer.md, "A card with no room for the
  // accumulation"; R495), for whoever shows the setting: `NoMemory` once the card's budget had no
  // room for it or the device refused it, at the load, at a resize or at a switch, until it is
  // asked for again (`request_accumulation`); and what was refused then, empty otherwise. Asked
  // between frames, on the renderer's thread.
  AccumulationOffReason accumulation_off_reason() const noexcept;
  const MemoryRefusal& accumulation_refusal() const noexcept { return accumulation_refusal_; }
  // What the card's budget answered the last time it was asked, and the numbers (renderer.md, "The
  // budget asked first"): `DoesNotFit` beside `NoMemory` is a fall decided before anything was
  // made, and another answer beside it one the device refused.
  const AccumulationFit& accumulation_fit() const noexcept { return accumulation_fit_; }
  // The device bytes of the Hi-Z pyramid and the depth image (R4 stage 1): zero until a frame or a
  // setting reads them — two-pass occlusion or the occlusion term for the one, the direct path or
  // the resolve by pixel class for the other.
  u64 hiz_bytes() const noexcept { return targets_.hiz.size; }
  u64 depth_bytes() const noexcept {
    return targets_.depth.image.valid() ? targets_.depth.bytes : 0;
  }

  // The overlay pass (overlay.h, ADR-0054), for its textures; a frame draws it when
  // `FrameDesc::overlay` names lists. A texture is removed only once no frame in flight reads it,
  // which this waits for.
  OverlayPass& overlay() noexcept { return overlay_; }

  // **Frame passes** (frame_pass.h, renderer.md "Frame passes"): `fn` is called with `user` inside
  // every shaded frame's graph build at `stage`, after the resolve and before the encode and the
  // overlay. `zone` names the GPU timer zone the pass records under (it must outlive the renderer,
  // a string literal); the renderer sums it into `Stats::gpu_frame_passes`. The first registration
  // makes the linear colour image the passes draw into and its two pipelines (the resolve into it
  // and the encode out of it), waiting for the device; a renderer with none never makes them.
  // False, with `error`, when `k_max_frame_passes` are registered or a resource cannot be made.
  // Never between `begin_frame` and `submit_frame`.
  bool add_frame_pass(FramePassStage stage, FramePassFn fn, void* user, const char* zone,
                      std::string* error = nullptr);
  // Removes the registration of `fn` with `user`, waiting for the device; the last one's removal
  // frees the linear image, so the frames after it are exactly what they were before the first.
  void remove_frame_pass(FramePassFn fn, void* user) noexcept;
  u32 frame_pass_count() const noexcept { return frame_pass_count_; }
  // **Frame steps** (frame_step.h, renderer.md "Frame steps"; ADR-0081): `fn` is called with
  // `user` at the top of every recorded frame's graph build, before its first pass, in every frame
  // mode, in the order registered; `commit`, when not null, by `submit_recorded` once the queue has
  // accepted that recording, never for one that failed. `zone` names the GPU timer zone the step's
  // passes record under (a string literal); the renderer sums it into `Stats::gpu_frame_steps`.
  // Makes nothing and waits for nothing. False, with `error`, past `k_max_frame_steps`, without a
  // function or a zone, for `fn` with `user` registered already, or for a zone name another step
  // uses (frame_step.h, "One zone a frame"). Never between `begin_frame` and `submit_frame`.
  bool add_frame_step(FrameStepFn fn, FrameStepCommitFn commit, void* user, const char* zone,
                      std::string* error = nullptr);
  // Removes the registration of `fn` with `user`, waiting for the device so the frames in flight
  // have finished with the step's buffers.
  void remove_frame_step(FrameStepFn fn, void* user) noexcept;
  u32 frame_step_count() const noexcept { return frame_step_count_; }
  u32 frames_in_flight() const noexcept { return desc_.frames_in_flight; }
  // **The frame's place** (frame_places.h; renderer.md, "The frame's place"; R419): which region
  // of the scene's place-keyed tables the next recording writes, stepped for every recording the
  // queue accepted. A host's frame step is handed it (`FrameStepContext::place`); a case reads it.
  const FramePlaces& frame_places() const noexcept { return places_; }
  // Whether the last recorded frame's second pool write was given last frame's table and poses
  // (false without the inputs, at three frames in flight, on a first frame, after a table change
  // or a recording that was not submitted): what a case of the guard asks.
  bool motion_reads_last_inputs() const noexcept;
  void remove_overlay_texture(u32 texture) noexcept {
    frames_.wait_idle();
    overlay_.remove_texture(texture);
  }

  // Recompiles every shader whose source changed and rebuilds the pipelines when any did,
  // naming the ones that changed. False only when the pipelines could not be rebuilt, which is
  // fatal for the caller; a shader that does not compile is not a failure — it keeps its last
  // good version and its diagnostics land in `error`.
  // **It never waits for a runner and never frees a module one reads** (R402b, R496, R527): while
  // the pipeline queue, a settings change's runner or the accumulation switch's has work, nothing
  // is reloaded and `changed` is empty; the saved source is still changed at the first poll that
  // finds all three idle. Called between frames, on the thread that asks them.
  bool poll_shaders(Vector<std::string>& changed, std::string* error = nullptr);
  // What `poll_shaders` does once a shader changed: the pipelines made again from the modules as
  // they are, a set the queue is making forgotten first (R402), a pending settings change with it
  // (R405) and what the accumulation's switch made, which the next frame's start begins again
  // (R496). It replaces no module; asked with a runner at work, which `poll_shaders` never does, it
  // waits for the job in flight. Public for the cases.
  bool reload_pipelines(std::string* error = nullptr);

  // **The scene's pipelines as one list** (R377; scene_pipeline_list.h; renderer.md, "Where
  // pipelines are created"): the facts this renderer's GPU scene declares, and the list those
  // facts, its resolved settings and the settings read at its load give. What a case holds the
  // device's creations equal to; nothing reads it on the frame's path.
  ScenePipelineFacts pipeline_facts() const;
  Vector<ScenePipeline> pipeline_list() const;

  // **A settings change swapped at a frame's boundary** (R405, its second part; ADR-0087 decision
  // 9; renderer.md, the section of that name; scene_renderer_swap.cpp). `next` is settings resolved
  // against this renderer's device and scene. Where `settings_change` (settings_swap.h) calls the
  // change a swap — the shadow maps' mode or size and nothing else — the descriptions the drawn
  // table lacks are made on a runner of their own, at the lowest priority, into a pending table,
  // while the frames go on drawing the old one; the first frame's start that finds them all made
  // waits for the device, makes the cascades' room again in the GPU scene and the renderer (the
  // scene's runs, the atlas, the cull and statistics blocks), puts the new pipelines in by slot and
  // the new maps' settings in, and the old pipelines go once that frame's slot comes round again.
  // A second change supersedes the first; asking for the drawn settings drops a pending change.
  // True when asked, or when nothing differs; false, with `error` and nothing asked, where the
  // change is not one the swap makes (the caller rebuilds, as before R405). Between frames only.
  bool request_settings(const ResolvedSettings& next, std::string* error = nullptr);
  // Blocks until the asked change's pipelines are made or failed, so the next frame's start swaps
  // it in: a host's call that wants its next frame drawn with the change, never the frame's thread.
  void finish_settings_swap();
  gfx::PipelineSwapState settings_swap_state() const noexcept;
  u64 settings_swaps() const noexcept;  // changes swapped in since the load
  // The last asked change was not put in whole (its pipelines failed, or its room or atlas could
  // not be made), so the settings drawn are not the asked ones: the caller rebuilds, as for a
  // change the swap does not make. A plain read of a flag the frame's start sets.
  bool settings_swap_failed() const noexcept { return swap_failed_; }

  // **The accumulation switched in a running session** (R496; renderer.md, "The accumulation
  // switched in play"; src/accumulation_switch.cpp): asks for the engine's own accumulation on or
  // off. The pipelines the other side needs are made on a thread of their own while the frames go
  // on as they are; the first frame's start that finds them made waits for the device, makes or
  // gives back the images, the inputs and the frame pass, and draws the other side from no history.
  // A card with no room for it stays at off, and `accumulation_off_reason` says so. Asking for what
  // is drawn takes back a switch not made yet. False, with `error` and nothing asked, on the direct
  // path, beside a named provider, under `mean`, or for a module the library has not. Asked inside a
  // frame it is begun at the next one's start. A renderer nobody asks holds a null pointer and
  // makes nothing.
  bool request_accumulation(bool on, std::string* error = nullptr);
  // Blocks until the asked switch's pipelines are made or failed, so the next frame's start
  // switches: a case's or a tool's call, never the frame's.
  void finish_accumulation_switch();
  bool accumulation_switching() const noexcept;  // asked for, and the other side still drawn
  u64 accumulation_switches() const noexcept;    // made since the load

 private:
  struct Pipelines {
    gfx::PipelineHandle direct;
    gfx::PipelineHandle hardware;
    gfx::PipelineHandle vertex;
    gfx::PipelineHandle vertex_fallback;  // the indexed draw's overflow: capacity-drawn
    // The cascaded shadow maps' depth-only draws: the picture's own rasterizer — the mesh path's
    // mesh stage, or the vertex path's indexed (and fallback) or capacity vertex stage — with no
    // fragment stage and the atlas as its depth attachment.
    gfx::PipelineHandle shadow;
    gfx::PipelineHandle shadow_fallback;
    // **Alpha-tested clusters** (renderer.md, "Alpha-tested geometry"): each rasterizer's masked
    // variant, built only for a scene with a masked material and drawn after the opaque draw over
    // the same run — the picture's, the indexed draw's overflow, and the cascades' depth-only two.
    gfx::PipelineHandle hardware_masked;
    gfx::PipelineHandle vertex_masked;
    gfx::PipelineHandle vertex_fallback_masked;
    gfx::PipelineHandle shadow_masked;
    gfx::PipelineHandle shadow_fallback_masked;
    // R226: a traced frame's drawn-only entries by the mesh rasterizer, and the alpha-tested pairs
    // of the same entries; made only under `renderer.trace.raster_drawn_only`.
    gfx::PipelineHandle drawn_only;
    gfx::PipelineHandle drawn_only_masked;
    gfx::PipelineHandle resolve;
    gfx::ComputePipeline software;
    gfx::ComputePipeline fold;  // fold_args.slang: folded arguments from GPU counts (T165)
    gfx::ComputePipeline cull;
    // The cull's instance pass, its pair pass over the survivors' items, and the meshes' spheres
    // (R16, R173; src/cull_instances.h).
    gfx::ComputePipeline cull_instances;
    gfx::ComputePipeline cull_items;
    gfx::ComputePipeline mesh_bounds;
    // The nodes in front of it (R188 stage 1, src/cull_nodes.h): the node pass, the instance pass
    // from its survivors, the measure and the guard.
    gfx::ComputePipeline cull_nodes;
    gfx::ComputePipeline cull_node_instances;
    gfx::ComputePipeline cull_node_measure;
    gfx::ComputePipeline cull_node_guard;
    gfx::ComputePipeline expand;  // vertex_expand.slang: the indexed draw's indices
    gfx::ComputePipeline deform;
    // The static shape stage over one instance's **whole mesh**, not over the cut: a cache the
    // next frame's cut can start from has to cover every cluster the cut might name.
    gfx::ComputePipeline deform_cache;
    // The pool's allocator, three passes of one shader (R104): the tiles' scans, the tiles'
    // cursors, the blocks.
    gfx::ComputePipeline deform_alloc_tiles;
    gfx::ComputePipeline deform_alloc_scan;
    gfx::ComputePipeline deform_alloc_place;
    // live_fit.slang (W241; live_fit.h): a live body's levels fitted to its state, built only for
    // a scene with a body `renderer.water.live_levels` left its levels.
    gfx::ComputePipeline live_fit_pyramid;
    gfx::ComputePipeline live_fit_spans;
    gfx::ComputePipeline live_fit_write;
    gfx::ComputePipeline hiz;
    gfx::ComputePipeline records;
    // clas_records.slang's ranges (two dispatches, and five more past the capacity: the cut's
    // three and the kept two) and emit pass, each [0] for a frame with no cache and [1] for one
    // with (R106: the plain variant never asks whether an instance is cached). The cut's three are
    // one entry point each, made for both.
    gfx::ComputePipeline record_count[2];
    gfx::ComputePipeline record_ranges[2];
    gfx::ComputePipeline record_keep_cut[2];
    gfx::ComputePipeline record_keep_ties[2];
    gfx::ComputePipeline record_keep_fine[2];
    gfx::ComputePipeline record_kept_count[2];
    gfx::ComputePipeline record_kept[2];
    gfx::ComputePipeline record_emit[2];
    gfx::ComputePipeline cache[4];         // the cluster cache's scan, evict, assign, references
    gfx::ComputePipeline tlas_references;  // tlas_references.slang: the BLAS addresses in
    // tlas_references.slang, `blas_compact_main` (R143): the bottom-level records of the instances
    // that reference anything, which the build reads.
    gfx::ComputePipeline blas_compact;
    // clas_chunks.slang (R152): each chunk of the frame's cluster set's count, from the one built
    // count, before the chunks' builds.
    gfx::ComputePipeline clas_chunks;
    gfx::ComputePipeline trace;
    // resolve_half_sun.slang: the sun's ray once per 2x2 block of the half-rate columns (R126;
    // renderer.md, "A shading rate by region"), built only where the resolve traces shadows.
    gfx::ComputePipeline half_sun;
    // motion.slang (R154): built only under `renderer.reconstruction.inputs`.
    // The same module's `sun_pass_main`: the sun's ray for every pixel, a bit a pixel (R283), built
    // only where the resolve's pipelines are made with the sun pass.
    gfx::ComputePipeline sun_pass;
    // water_reflect_pass.slang (R380): the water's reflection rays and their hits' shading, built
    // only for a renderer that draws them in a pass of their own (`water_reflect_pass_`).
    gfx::ComputePipeline water_reflect;
    gfx::ComputePipeline motion;
    // gi_update.slang: the world-space cache's sample and fold passes (R69; renderer.md, "Indirect
    // light: the world-space cache"), built only where `renderer.gi.mode` is on.
    gfx::ComputePipeline gi_sample;
    gfx::ComputePipeline gi_shade;  // R564, `renderer.gi.split`: the hits the sample pass listed
    gfx::ComputePipeline gi_fold;
    // pair_expand.slang: a streamed world's changed pair-table entries, from its instance table.
    gfx::ComputePipeline pair_expand;
    // The same module's numbering of a set's first pairs by runs, and the expansion of the runs'
    // pairs (T154).
    gfx::ComputePipeline pair_shift;
    gfx::ComputePipeline pair_expand_runs;
    // A frame with a frame pass: the resolve into the linear colour image, and the output encode
    // out of it into the frame's target (frame_encode.slang). Made by the first `add_frame_pass`.
    gfx::PipelineHandle resolve_linear;
    gfx::PipelineHandle encode;
    // **The resolve by pixel class** (R151; resolve_classes.cpp; renderer.md, "The resolve by pixel
    // class"), built only under `renderer.resolve.classes`: the classify pass (the class as depth),
    // and the resolve with a depth-equal test and no depth write — the scene's own module, and for
    // a scene with water the module without it — each for the frame's target [0] and for the frame
    // passes' linear image [1].
    gfx::PipelineHandle classify;
    gfx::PipelineHandle resolve_class[2];
    gfx::PipelineHandle resolve_class_plain[2];
    // R287 (`renderer.resolve.class_fold`): a class's own pipeline of the scene's module, the
    // class a constant of it.
    gfx::PipelineHandle resolve_class_folded[2][gfx::k_resolve_classes];
    void destroy(const gfx::Device& device) noexcept;
  };
  // One view's slice of the screen-sized buffers. Every view rasterizes into its own region of
  // one visibility buffer and builds its own Hi-Z pyramid in one pyramid buffer, both packed back
  // to back, so a view's passes address their region from element zero and every shader below the
  // resolve stays view-local — which is why the rasterizers and `hiz_build.slang` needed no
  // change at all for multi-view (04 §4.6).
  struct ViewTarget {
    u64 vis_offset = 0;  // first element of this view's region of the visibility buffer
    u32 width = 0;
    u32 height = 0;
    u32 hiz_mips = 0;
    u32 hiz_offsets[gfx::k_hiz_max_mips] = {};  // elements into the shared pyramid buffer
    u32 hiz_dispatches = 0;   // how many workgroup folds the pyramid takes, six mips at a time
    u32 level_base = 0;       // first of this view's blocks in `hiz_levels`
    u32 coverage_offset = 0;  // this view's per-tile mask, behind every view's pyramid
    u32 coverage_pitch = 0;   // tiles per row of it
    u64 half_offset = 0;      // this view's first word of the half pass's answers (R126)
  };
  // Screen-sized resources, recreated on resize. The visibility buffer is always made; the depth
  // image and the Hi-Z only for a frame that reads them (`ensure`; R4 stage 1, renderer.md, "The
  // targets a frame reads"): under traced shadows neither is read on the defaults.
  struct Targets {
    gfx::ImageResource depth;  // the direct path's depth buffer, and the resolve's pixel classes
    // The depth image's view, the render graph's depth attachment (F34).
    gfx::ImageViewHandle depth_view;
    gfx::BufferResource vis;   // the visibility buffer: u64 per pixel, the views back to back
    gfx::BufferResource hiz;   // the Hi-Z pyramids of the farthest depth, the views back to back
    u64 hiz_words = 0;         // its size in f32 words, laid out by `create` whether made or not
    u32 depth_width = 0;       // the depth image's size: the whole target, every view's rectangle
    u32 depth_height = 0;
    // The half pass's answers, one u32 per 2x2 block of every view's region, back to back (R126;
    // renderer.md, "A shading rate by region"), each view's followed by the sun pass's mask, a bit
    // a pixel, where the renderer runs the sun pass (R283, R288): made by the first frame that
    // records either pass, so a frame at full rate keeps none resident. Under the water's
    // reflection pass (R380) the mask's words are always there and two planes of radiance follow
    // them, 24 bytes a pixel.
    gfx::BufferResource half;
    u64 half_words = 0;
    Vector<ViewTarget> views;
    u32 width = 0;  // the largest source rectangle: the raster passes' render area
    u32 height = 0;
    // 2 x dispatches per view: stable storage for the pass bodies, which capture by pointer.
    Vector<gfx::HizParams> hiz_levels;
    bool hiz_dirty = true;
    // `want_sun_mask`: the renderer's resolve reads the sun pass (R283), fixed for its life, so
    // each view's share of `half` takes the mask behind its blocks; without it, the blocks alone.
    // `want_water_reflect` (R380), as fixed: the mask and the reflection's planes behind it.
    bool create(const gfx::Device& device, const ViewSet& views, bool want_hiz, bool want_depth,
                bool want_sun_mask, bool want_water_reflect, std::string* error);
    // Makes the Hi-Z and the depth image if a frame wants them and they are not made: at a create
    // or a resize, or at the frame a setting first asks for one (never in a steady state, since a
    // made target is kept until the next resize). A new pyramid is marked dirty, so it is cleared.
    bool ensure(const gfx::Device& device, bool want_hiz, bool want_depth, std::string* error);
    void destroy(const gfx::Device& device) noexcept;
  };

  // `take_early` false (the load, R377): an early resolve the scene's key matches is left for
  // `take_early_resolve`, which `create` calls once the load's batch has ended.
  bool create_pipelines(std::string* error, bool take_early = true);
  // R383: one of `describe_scene_pipelines`' entries (scene_pipeline_descs.h) made real: its slot
  // in `pipelines_` (a compute pipeline's, or a graphics or mesh pipeline's handle), its stages
  // from the library over the scene's set's layout, and its creation in the caller's batch.
  struct PipelineSlotRef {
    gfx::ComputePipeline* compute = nullptr;
    gfx::PipelineHandle* pipeline = nullptr;
  };
  PipelineSlotRef pipeline_slot(ScenePipelineSlot slot, u8 index) noexcept;
  bool graphics_desc_from(const ScenePipelineDesc& entry, gfx::GraphicsPipelineDesc& out,
                          std::string* error);
  bool create_described(const ScenePipelineDesc& entry, std::string* error);
  bool take_early_resolve(std::string* error);
  ResolveKey early_resolve_key(const gfx::Shader& resolve) const;
  // Whether the renderer's settings read the Hi-Z (two-pass occlusion, the occlusion term of the
  // LOD threshold) and the depth image (the direct path, the resolve by pixel class while its
  // tunable names a mode and its pipelines are made) at a create or a resize.
  bool targets_hiz_wanted() const noexcept;
  bool targets_depth_wanted() const noexcept;
  // One frame's plan of the resolve by pixel class (resolve_classes.cpp; empty when it is off).
  ResolveClassPlan plan_frame_classes(u64 frame_index, bool frame_passes_on) const;
  bool create_color_target(std::string* error);
  bool create_shadow_maps(std::string* error);
  void destroy_shadow_maps() noexcept;
  // Declares every pass, compiles, and executes, all in one function: the render graph stores
  // pass bodies in an arena and requires them to capture by reference, so every parameter block
  // a body pushes has to still be alive when execute() records it.
  bool record_frame(const FrameDesc& frame, gfx::RgImage color_handle, std::string* error);
  void collect_slot(u32 slot);
  // R327: the bounce's counts of the frame that last used this slot, for its own `FrameStats`.
  FrameGiCounts frame_gi(u32 slot) const noexcept;
  // R228: the calling thread at the frame priority asked of it (`Desc::frame_priority` or the
  // named tunable), and the priority a thread had put back to it.
  void apply_frame_priority() noexcept;
  void restore_frame_priority() noexcept;
  void record_capture(u32 slot) const;
  void fold_visible(u32 slot);
  void fold_sky(u32 slot);
  // The world-space cache's counts of the frame that last used this slot (Stats::gi).
  void fold_gi(u32 slot);
  void fill_view_layout() noexcept;
  // The frame's point of the sun's disc, into a view's block (sun_disc.cpp; R455).
  void fill_sun_disc(gfx::ResolveParams& resolve, const FrameDesc& frame, u32 view, f32 offset_x,
                     f32 offset_y);
  SunDiscState sun_disc_state_;
  u32 sun_disc_word_ = 0;
  // The switch as the load read it: what every pipeline of this renderer carries, whenever made.
  bool sun_disc_on_ = false;
  bool read_visibility(CapturedFrame& out, const CaptureChannels& channels, std::string* error);
  bool read_motion(CapturedFrame& out, std::string* error);
  bool read_color(const CaptureChannels& channels, CapturedFrame& out, std::string* error);
  bool create_motion(std::string* error);
  bool create_reconstruction(std::string* error);  // reconstruction_pass.cpp (R159)
  // Sampling over time's inputs (src/motion_pass.h): null unless `renderer.reconstruction.inputs`.
  class MotionPass* motion_ = nullptr;
  // The cull's instance pass and its buffers (src/cull_instances.h; R16, R173): made with the
  // renderer, its buffers sized by the first frame that culls instances first.
  struct CullInstances* cull_instances_ = nullptr;
  // The live bodies' levels fitted to their state (W241; live_fit.h, src/live_fit.cpp): empty, and
  // records nothing, for a scene with no body `renderer.water.live_levels` left its levels.
  // `live_fit_of_` is each fitted body's place among the scene's live ones.
  LiveFitPass live_fit_;
  Vector<u32> live_fit_of_;
  Vector<u64> live_fit_grids_;  // this recording's grid records, one a fitted body
  bool create_live_fit(std::string* error);
  // Records the pass where there is a body to fit, and hands back the LOD table's handle: `table`
  // where the frame had imported it, an import of its own otherwise. `record_frame` declares it
  // with the scene's other tables, so every pass that reads the scene stands after the fit.
  gfx::RgBuffer record_live_fit(gfx::RenderGraph& graph, gfx::RgBuffer table);
  // The engine's own accumulation (src/accumulation_pass.h): null unless
  // `renderer.reconstruction.accumulation` is on or mean, and the device had room for it.
  class AccumulationPass* accumulation_ = nullptr;
  // **The fall to off** (src/accumulation_fallback.cpp; R495). `create_inputs` makes the motion
  // pass, `create_accumulation` that and all the accumulation needs, `resize_accumulation` the
  // screen-sized part of it again; where either returned false, `fall_from_accumulation` is the one
  // place that decides: false with `why` for anything but memory refused under `on`, and otherwise
  // the whole of off, in `resolved_` and on the device, said once in the log.
  MemoryRefusal accumulation_refusal_;  // what made this renderer fall; empty while it has not
  MemoryRefusal linear_refusal_;        // `create_linear_target`'s last, empty where it was made
  // **The budget asked first**: whether `wanted`'s accumulation fits, whole or (`screen_only`) what
  // a resize makes again. Asked by the load, a resize and a switch on, once each; a false is a
  // refusal like the device's, and `accumulation_refused` says so. It keeps the answer, and the
  // bytes a resize gives back before it asks.
  AccumulationFit accumulation_fit_;
  u64 accumulation_screen_bytes_ = 0;
  bool accumulation_fits(const ResolvedSettings& wanted, bool screen_only, std::string* why);
  bool create_inputs(std::string* error);
  bool create_accumulation(std::string* error);
  bool resize_accumulation(std::string* error);
  void release_accumulation_screen() noexcept;
  bool fall_from_accumulation(const std::string& why, std::string* error);
  MemoryRefusal accumulation_refused() const noexcept;
  void leave_accumulation() noexcept;
  void leave_inputs() noexcept;
  void destroy_linear_pipelines() noexcept;
  // **The switch in play** (src/accumulation_switch.h, R496): null until a host first asks.
  struct AccumulationSwitch;
  AccumulationSwitch* switch_ = nullptr;
  static bool make_switch_entry(void* context, const gfx::PipelineJob& job);
  bool start_accumulation_switch(std::string* error);
  void adopt_accumulation_switch();  // at a frame's start, before its first command
  void switch_accumulation(bool on);
  void drop_accumulation_switch() noexcept;  // what is being made forgotten, its job ended
  void end_accumulation_switch() noexcept;
  // The sun's ray on alternating pixels (src/sun_alternate.h; R162): null unless
  // `renderer.shadow.sun_alternate` is on beside what it needs (settings.cpp says what). The
  // functions are sun_alternate.cpp's; `dispatch_sun_pass` records one view of the sun pass, with
  // whichever of the two pipelines its slot holds.
  class SunAlternate* sun_alternate_ = nullptr;
  void embed_sun_alternate();
  bool sun_alternates(const ResolvedSettings& resolved) const noexcept;
  bool create_sun_alternate(std::string* error);
  void destroy_sun_alternate() noexcept;
  void dispatch_sun_pass(gfx::CommandList cb, u32 view, u64 resolve_address, u32 width,
                         u32 height) const;
  // A provider found by name (src/reconstruction_pass.h; R159): null unless
  // `renderer.reconstruction.provider` names one other than the engine's own.
  class ReconstructionPass* reconstruction_ = nullptr;
  // The eye's adaptation (src/exposure_pass.h; R168): null unless `renderer.exposure.adapt` or the
  // scene's `Sky.exposure: Adapted`.
  class ExposurePass* exposure_ = nullptr;
  // The white balance (src/white_balance_pass.h; R391, R400): null unless a white was named.
  class WhiteBalancePass* white_balance_ = nullptr;
  // The lens's scattered light (src/glare_pass.h; R473): null unless `renderer.display.glare`.
  class GlarePass* glare_ = nullptr;
  // The edge filter (src/edge_filter_pass.h; R478): null unless `renderer.edge_filter`.
  class EdgeFilterPass* edge_filter_ = nullptr;
  // Which level of each texture the frames asked for (src/texture_feedback.h; R172): null unless
  // `renderer.textures.feedback` names a file.
  class TextureFeedback* texture_feedback_ = nullptr;
  // The texture residency's own feedback (R172 stage 2), one pixel in sixteen, recorded by
  // `record_frame` after the resolve: null unless the scene's textures have a ceiling.
  class TextureFeedback* texture_residency_ = nullptr;
  bool record_texture_residency(gfx::RenderGraph& graph, u32 slot, u64 frame_index,
                                gfx::RgBuffer visibility, u32 view_count,
                                const FramePassView* views, const gfx::FrameEye& eye,
                                std::string* error);
  u32 view_count() const noexcept { return views_.size(); }
  // R298: the ray pass's count words of the frame that last had `slot`, added to `tie_totals_`,
  // logged and zeroed, and this frame's number written (src/scene_renderer_ties.cpp).
  void fold_tie_counts(u32 slot, u64 frame_index) noexcept;
  // Sets the count's flag and view `v`'s words in `slot` on the view's ray parameters, when
  // counting.
  void set_tie_count(gfx::RayVisibilityParams& ray, u32 slot, u32 v) const noexcept;
  // Where view `v`'s count words are in `slot`'s ray block: behind every view's parameters.
  u64 tie_counts_offset(u32 v) const noexcept;
  RayTieCounts tie_totals_;
  // **The ray path's drawn-only instances by the rasterizer** (R226; renderer.md, "Drawn-only
  // instances by the rasterizer in a traced frame"; src/scene_renderer_drawn_only.cpp).
  // `drawn_only_frame`: whether the untraced instances' drawn entries leave this frame's records
  // for the pass below — the switch, a traced frame (`traced`: the ray path with the cull on) that
  // is not the reference's (`rt_complete`), and no `drawn_only_refusal` (`caster_instances`: the
  // frame's), which `Stats::drawn_only_refused` counts and the log says once. Sets
  // `Stats::drawn_only`.
  bool drawn_only_frame(bool traced, bool rt_complete, bool caster_instances) noexcept;
  // What `record_frame` hands the pass: its graph handles and the views' run 0 draw blocks, which
  // live until the graph has executed.
  struct DrawnOnlyInputs {
    const gfx::ClusterDrawParams* draws = nullptr;  // view v's run 0 block at `v * draw_stride`
    u32 draw_stride = 0;
    u32 views = 0;
    gfx::RgBuffer vis, args, visible, pool, slots, fade;
    bool deform = false;  // the frame has a deformed-vertex pool: `pool` and `slots` are read
    bool fading = false;  // the cross-fade's tables are read by the masked variant
    // `record_frame`'s scene reads at one access, as its other helpers are given them.
    void (*read_scene)(void* user, gfx::PassBuilder& builder, gfx::Access access) = nullptr;
    void* user = nullptr;
  };
  // One raster pass, "drawn only", after the trace: run 0 of every view through
  // `Pipelines::drawn_only` (and `drawn_only_masked` in a scene with an alpha-tested material)
  // into the traced visibility buffer, under the frame's "hw" zone.
  void add_drawn_only_pass(gfx::RenderGraph& graph, const DrawnOnlyInputs& in);
  // The module's embedded SPIR-V into the library; nothing is loaded until a pipeline names it.
  void add_drawn_only_shader();
  bool drawn_only_refused_logged_ = false;  // a frame was refused the switch, said once
  // **The water's reflection in a pass of its own** (R380; src/scene_renderer_water_reflect.cpp).
  // `latch_water_reflect_pass` reads `renderer.water.reflect_pass` once, at the creation and after
  // the views are laid out, and says in the log why it refuses it; `water_reflect_pass_frame`:
  // whether a frame of this shading mode records the pass.
  void add_water_reflect_shaders();
  void latch_water_reflect_pass(const GpuScene& scene);
  bool water_reflect_pass_frame(u32 shade_mode) const noexcept;
  struct WaterReflectInputs {
    gfx::RgBuffer planes;  // `Targets::half`, whose last words a view are the pass's
    u32 views = 0;
    // What a hit's light and the air before it read: the sky's transmittance, view, aerial and
    // frame tables, and the bounce's cells. A handle the frame did not import is not valid, and
    // declares nothing.
    gfx::RgBuffer light[5];
    gfx::RgBuffer far_field[3];    // the reflections' far structures (R260), as `light`
    u64 params[k_max_views] = {};  // each view's resolve block, which the pass reads as it is
    // What the receiver's reconstruction and the rays read: `record_frame`'s declaration for the
    // sun passes, by its own handles. Called while the pass is added, so `user` outlives it.
    void (*receiver)(const void* user, gfx::PassBuilder& builder) = nullptr;
    const void* user = nullptr;
    template <typename Reads>
    void read_as(const Reads& reads) noexcept {
      receiver = [](const void* own, gfx::PassBuilder& b) { (*static_cast<const Reads*>(own))(b); };
      user = &reads;
    }
  };
  void add_water_reflect_pass(gfx::RenderGraph& graph, const WaterReflectInputs& in);
  // R564, `renderer.gi.split` (scene_renderer_gi_split.cpp): where a view's list of hits lies in
  // the cache's buffer, the lists' headers emptied before a step, the pass that lights a step's
  // hits, and the frame's counts copied with the hits in their word.
  struct GiHitsInputs {
    gfx::RgBuffer cache;
    u32 views = 0;
    u32 step = 0;
    u32 flags = 0;                 // the step's `gfx::GiStepPush` flags but for the view's number
    bool last = false;             // the frame's own step, which is timed; the pre-roll's are not
    u64 params[k_max_views] = {};  // each view's resolve block
    // What the sample pass declares it reads: called while the pass is added, as
    // `WaterReflectInputs::receiver` is.
    void (*reads)(const void* user, gfx::PassBuilder& builder) = nullptr;
    const void* user = nullptr;
    template <typename Reads>
    void read_as(const Reads& own_reads) noexcept {
      reads = [](const void* own, gfx::PassBuilder& b) { (*static_cast<const Reads*>(own))(b); };
      user = &own_reads;
    }
  };
  u64 gi_hit_block_at(u32 view) const noexcept;
  void add_gi_list_reset(gfx::RenderGraph& graph, gfx::RgBuffer cache, u32 views);
  void add_gi_hits_pass(gfx::RenderGraph& graph, const GiHitsInputs& in);
  void copy_gi_tail_counts(gfx::CommandList cb, gfx::BufferHandle target, u64 at) const;
  bool water_reflect_pass_ = false;
  // The frame steps (frame_step.h; src/frame_step.cpp): called by `record_frame` before its first
  // pass and by `submit_recorded` after an accepted submission.
  bool record_frame_steps(gfx::RenderGraph& graph, gfx::BindlessSet& bindless, u32 slot,
                          u64 frame_index, std::string* error);
  void commit_frame_steps(u32 slot, u64 frame_index, u64 value) noexcept;
  f64 frame_step_zones_ms() const noexcept;
  struct FrameStepEntry {
    FrameStepFn fn = nullptr;
    FrameStepCommitFn commit = nullptr;
    void* user = nullptr;
    const char* zone = "";
  };
  FrameStepEntry frame_steps_[k_max_frame_steps];
  u32 frame_step_count_ = 0;

  // ---- the pipeline queue (R402; scene_renderer_queue.cpp) ----------------------------------
  // The pipelines whose choice a tile's facts change: the resolve, its linear twin, the half-rate
  // sun pass, the sun pass and the bounce's sample, each made only where the load made its own.
  struct FactPipelines {
    gfx::PipelineHandle resolve;
    gfx::PipelineHandle resolve_linear;
    gfx::ComputePipeline half_sun;
    gfx::ComputePipeline sun_pass;
    gfx::ComputePipeline gi_sample;
    gfx::ComputePipeline gi_shade;       // R564, only under `renderer.gi.split`
    gfx::ComputePipeline water_reflect;  // R380, only where the load made its own
    void destroy(const gfx::Device& device) noexcept;
  };
  // One set being made. Formed on the frame's thread before its `want`; read and written by the
  // runner's thread (`make_fact_set`) until its region is ready or failed, which the runner's lock
  // orders; then the frame's thread's again.
  struct FactSet {
    u32 facts = 0;  // `k_scene_fact_*` over the load's that the set draws: the region's id
    gfx::PipelineKey key = 0;
    ScenePipelineFacts pipeline_facts;
    const gfx::Shader* resolve = nullptr;
    const gfx::Shader* half = nullptr;  // where the resolve traces shadows
    const gfx::Shader* sun_alternate = nullptr;  // where the sun pass alternates (R162)
    const gfx::Shader* gi = nullptr;    // where the bounce is on
    const gfx::Shader* water_reflect = nullptr;  // where the reflection is a pass (R380)
    bool one_draw = false;
    bool linear = false;
    bool refused = false;        // a module could not be had: held for good, said once
    bool failed = false;         // its region failed: the same
    bool fallback_said = false;  // a later fact it does not cover draws its fallback: said once
    bool said = false;
    FactPipelines made;
    std::string error;  // the maker's
  };
  struct HeldMesh {
    u64 source = 0;  // `PlacementMeshData::source.source_hash` of the mesh held
    u32 facts = 0;   // what it lacked
  };
  bool create_pipeline_queue(std::string* error);
  static bool hold_for_facts(void* context, u32 facts);
  static bool make_fact_set(void* context, const gfx::PipelineJob& job);
  void request_fact_set(u32 lack);
  bool make_fact_pipelines(FactSet& set) const;
  void adopt_fact_set();
  void drop_fact_set() noexcept;
  // The resolve's pipeline as the frame, its linear twin and the queue each describe it.
  static gfx::GraphicsPipelineDesc resolve_desc_of(const gfx::Shader& resolve,
                                                   const gfx::Specialization& specialization,
                                                   gfx::Format format,
                                                   gfx::PipelineLayoutHandle layout) noexcept;
  gfx::Specialization fact_specialization(const ScenePipelineFacts& facts) const;
  gfx::Specialization gi_sample_specialization(const ScenePipelineFacts& facts) const;
  std::unique_ptr<gfx::PipelineRunner> runner_;
  FactSet pending_;
  FactPipelines retired_set_;  // the set a swap took out, until the frames that drew with it end
  u64 retired_at_ = 0;         // `frames_ever_` at that swap
  u64 frames_ever_ = 0;      // frames submitted, never reset: `submitted_` is the stats' and resets
  u64 fact_generation_ = 0;  // one more at every `drop_fact_set`: a set asked again is a new key
  bool retired_held_ = false;
  u32 made_facts_ = 0;  // the facts adopted over the load's
  u32 swaps_ = 0;
  u64 holds_ = 0;
  Vector<HeldMesh> held_;  // per slot of the mesh room

  // ---- a settings change swapped at a frame's boundary (R405; scene_renderer_swap.cpp) --------
  // One description the pending table makes, with its modules got on the frame's thread (the
  // library is not the runner's to touch) and its key: the description's hash and its region.
  struct SwapEntry {
    ScenePipelineDesc desc;
    const gfx::Shader* stage = nullptr;
    const gfx::Shader* fragment = nullptr;
    gfx::PipelineKey key = 0;
  };
  static PipelineSlotRef slot_in(Pipelines& table, ScenePipelineSlot slot, u8 index) noexcept;
  static bool make_swap_entry(void* context, const gfx::PipelineJob& job);
  bool create_swap_entry(Pipelines& table, const SwapEntry& entry, std::string* error);
  void adopt_settings_swap();  // at a frame's start, before its first command
  bool make_cascade_blocks(u32 cascades, std::string* error);  // the cull and statistics blocks
  void drop_settings_swap() noexcept;  // a pending change forgotten, its job in flight ended
  std::unique_ptr<gfx::PipelineRunner> swap_runner_;  // made at the first change, with `swap_`
  std::unique_ptr<gfx::PipelineSwap> swap_;           // one a runner's life: its ids are its own
  Vector<SwapEntry> swap_entries_;         // the pending change's descriptions the drawn table lacks
  Vector<ScenePipelineDesc> swap_dropped_;  // the drawn ones its list does not name
  Pipelines pending_table_;                 // written by the runner until its region is made
  Pipelines retiring_table_;                // what the last swap took out
  ResolvedSettings pending_settings_;
  std::string swap_error_;  // the maker's
  bool swap_failed_said_ = false;
  bool swap_broken_ = false;  // a change's room could not be made: every later change rebuilds
  bool swap_failed_ = false;  // the last asked change is not what draws (`settings_swap_failed`)
  u64 swap_clock_skip_ = 0;   // frames `finish_settings_swap`'s waits completed, on the swap's clock

  const gfx::Device* device_ = nullptr;
  GpuScene* scene_ = nullptr;
  ResolvedSettings resolved_;
  Desc desc_;
  ViewSet views_;
  gfx::ShaderLibrary shaders_;
  Pipelines pipelines_;
  Targets targets_;
  // **Indirect light: the world-space cache** (R69; renderer.md, "Indirect light: the world-space
  // cache"): its cells, made once at load where `renderer.gi.mode` is on (`resolved_.gi_mode`) and
  // never by a frame; the first frame that records its passes clears it (`gi_reset_`).
  gfx::BufferResource gi_cache_;
  // A diagnostic (R331): the pad made just before the cache under `renderer.gi.cache_pad_mib`, held
  // as long as the cache so the cache's device address may move (the pages behind it are never
  // seen); nothing reads it, and with the tunable 0 (the default) there is none.
  gfx::BufferResource gi_pad_;
  u32 gi_count_ = 0;
  // The crowns' priors (crown_priors.h; renderer.md, "Indirect light", "Stage 7"): one record a
  // mesh and the grids behind them, made once at load beside the cache where a mesh has a crown.
  gfx::BufferResource gi_crowns_;
  u32 gi_crown_count_ = 0;
  // The meshes that face the sky everywhere (S105; shadow_cascades.h, `sky_facing_meshes`): one
  // word a mesh of the load, made once where the cascades are cut by their texels, which every
  // cascade's cull reads (gfx::CullParams::sky_facing); empty where no mesh is one.
  gfx::BufferResource sky_facing_;
  u32 sky_facing_count_ = 0;
  // Each mesh's caster rung error (G274; flora_motion.h, `caster_rung_meshes`), a float a mesh;
  // empty where no mesh has one. A camera run with G269's coarser cut reads it.
  gfx::BufferResource caster_rungs_;
  u32 caster_rung_count_ = 0;
  // Each mesh's own canopy (G304; flora_motion.h, `canopy_area_meshes`), a `gfx::CanopyArea` each;
  // empty where no mesh states one, or with `renderer.sward.canopy_lai` 0 at the renderer's making.
  gfx::BufferResource canopy_areas_;
  // The cache's own frame count: its stamps' clock and the sample pass's rotation, counted by the
  // frames that record its passes rather than taken from `FrameDesc::frame_index`, which a caller
  // that captures one pose again and again leaves at zero.
  u32 gi_frame_ = 0;
  bool gi_reset_ = true;
  // Where the frame before had its eye, for the pre-roll's cut test (gi_preroll.h).
  WorldPos gi_last_eye_{};
  bool gi_eye_known_ = false;
  // Frames the memory still holds for after a load or a cut (gi_preroll.h, `gi_memory_holds`).
  u32 gi_hold_frames_ = 0;
  gfx::FrameContext frames_;
  gfx::GpuTimer timer_;
  GeometryStreamer streamer_;
  gfx::RenderGraph* graph_ = nullptr;  // heap: RenderGraph is not default-constructible
  // The graph's lifetimes as a report (R4 stage 2): logged once each time
  // `renderer.graph.lifetimes` is turned on, from the frame recorded then.
  void log_graph_lifetimes();
  Vector<gfx::RenderGraph::Lifetime> lifetimes_;
  bool lifetimes_logged_ = false;
  gfx::ImageResource color_;  // the offscreen target, when the renderer owns one
  gfx::ImageViewHandle color_view_;  // its view, the render graph's attachment (F34)
  // The sun's depth atlas: one `shadow_map`-texel square per cascade, side by side, D32, drawn as
  // a depth attachment and sampled by the resolve through the scene's bindless set. It is sized
  // by the settings, not the screen, so a resize leaves it alone.
  gfx::ImageResource shadow_atlas_;
  gfx::ImageViewHandle shadow_view_;
  gfx::SamplerHandle shadow_sampler_;
  u32 shadow_texture_slot_ = gfx::BindlessSet::k_invalid_slot;
  u32 shadow_sampler_slot_ = gfx::BindlessSet::k_invalid_slot;
  ShadowCascades cascades_;
  // R461: this frame's lamps with a map, whose runs follow the cascades', and per frame slot how
  // many cascades it drew, which is where they began.
  LampShadowMaps lamp_maps_;
  Vector<u32> slot_cascades_;
  // The scene's fires (fire.h): its own and its placed props', found again when the tail changes,
  // and this frame's burnt at the world's clock (reserved once: a frame allocates nothing).
  FireSet fires_;
  SceneDecals decals_;  // R467 (decals.h): written behind the slot's light grid, where any
  // R213: the resolve's pipelines were made with the capped walk compiled in (`scene_light_cap`).
  bool light_cap_ = false;
  bool unshadowed_lamps_ = false;  // R464: as `light_cap_`, `SceneLightBits::unshadowed`
  // R459: the scene's lamps throw pictures and the frame lights them (`SceneLightBits::pictures`):
  // the pipelines were made to read them and each slot's buffer has room for their records.
  bool lamp_pictures_ = false;
  // R347: the frame's word for `gfx::ResolveParams::light_cap_rays`' upper half (renderer.md, "What
  // a traced hit is lit by"), 0 unless `renderer.lights.hits` is on and the pipelines carry its
  // bit.
  u32 hit_lamps_word(u64 frame_index) const noexcept;
  // **The far forest's hand-off** (renderer.md, "The far forest"): which of the load's far tiles
  // R283: the resolve's pipelines' `gfx::k_spec_resolve_diagnose` word (`resolve_diagnose_word`);
  // with its sun-pass bit every frame that shades records the sun pass before the resolve.
  u32 resolve_diagnose_ = 0;
  // are drawn, moved with every tail handed over (`set_dynamic_instances`).
  FarForestHandOff far_forest_;
  Vector<FrameFire> frame_fires_;
  Vector<FrameFire> frame_lamps_;  // the frame's lamps (R86), never handed to the medium
  // The frame's light grid's cells, built here and copied behind the slot's lights (R87): sized
  // once, `gfx::k_light_grid_words`, because the slot's buffer is written, not read back.
  Vector<u32> light_grid_cells_;
  // The frame's lights (lighting.h), made again in place every frame (R217): a local would zero its
  // 322-light array, 20 KiB, on every frame's entry, and nothing reads past its `light_count`.
  FrameLighting frame_lighting_;
  // The scene's sky: its provider, tables and pipelines (sky.h), the last frame's state and block.
  SkyPass sky_;
  OverlayPass overlay_;
  // The frame passes (frame_pass.h) and the linear colour image they draw into, its view and its
  // two bindless slots; nothing of it exists while no pass is registered.
  struct FramePassEntry {
    FramePassStage stage = FramePassStage::AfterResolve;
    FramePassFn fn = nullptr;
    void* user = nullptr;
    const char* zone = "";
  };
  FramePassEntry frame_passes_[k_max_frame_passes];
  u32 frame_pass_count_ = 0;
  gfx::ImageResource linear_;
  gfx::ImageViewHandle linear_view_;
  u32 linear_storage_slot_ = gfx::BindlessSet::k_invalid_slot;
  u32 linear_sampled_slot_ = gfx::BindlessSet::k_invalid_slot;
  bool create_frame_pass_pipelines(std::string* error);
  bool describe_frame_pass_pipelines(gfx::GraphicsPipelineDesc& resolve_desc,
                                     gfx::GraphicsPipelineDesc& encode_desc, std::string* error);
  // The split's pipelines that are wanted and not yet made (resolve_classes.cpp): the classify
  // pass and the target's two with the renderer's own, the linear image's two once a frame pass
  // or the UI layer has made the linear resolve. Nothing under `renderer.resolve.classes=off`.
  bool create_resolve_class_pipelines(bool linear, std::string* error);
  // `renderer.resolve.class_census`: the last frame's census as one log line (a capture's).
  void log_resolve_class_census();
  // What the last recorded frame's resolve drew: the classes, and those of them by the module
  // without water; 0 for the one fullscreen draw.
  u32 resolve_classes_drawn_ = 0;
  u32 resolve_classes_plain_ = 0;
  u32 resolve_classes_own_module_ = 0;  // R373
  bool create_linear_target(std::string* error);
  void destroy_linear_target() noexcept;
  // **The overlay's UI layer on an HDR target** (overlay.h, renderer.md "The overlay"): the
  // target's size in `k_overlay_layer_format`, which the overlay draws into and the frame encode
  // composites at paper white. Made, with the linear image and its pipelines, by the first HDR
  // frame with an overlay (`ensure_ui_layer`), and kept until the renderer is destroyed or resized.
  gfx::ImageResource ui_layer_;
  gfx::ImageViewHandle ui_layer_view_;
  u32 ui_layer_slot_ = gfx::BindlessSet::k_invalid_slot;
  bool ensure_ui_layer(std::string* error);
  bool create_ui_layer(std::string* error);
  void destroy_ui_layer() noexcept;
  // **The lamps' photometric webs** (R389; renderer.md, "A lamp's photometric web"): one sampled
  // image a web of the scene's `lamp_webs`, at one bindless slot each, made by `create` and kept
  // until the renderer is destroyed; `lamp_web_slots_` is what `FireSet::bind_webs` was given.
  struct LampWebImage {
    gfx::ImageResource image;
    gfx::ImageViewHandle view;
    u32 slot = gfx::BindlessSet::k_invalid_slot;
  };
  Vector<LampWebImage> lamp_web_images_;
  Vector<u32> lamp_web_slots_;
  bool create_lamp_webs(std::string* error);
  void destroy_lamp_webs() noexcept;
  // **The images the lamps throw** (R459; renderer.md, "A lamp's picture"): one a slide of the
  // scene's `lamp_slides`, and the clamped and the repeating sampler, each where a slide wants it.
  struct LampSampler {
    gfx::SamplerHandle sampler;
    u32 slot = gfx::BindlessSet::k_invalid_slot;
  };
  Vector<LampWebImage> lamp_slide_images_;
  Vector<LampSlideSlots> lamp_slide_slots_;
  LampSampler lamp_slide_samplers_[2];
  bool create_lamp_slides(std::string* error);
  void destroy_lamp_slides() noexcept;
  // The frame's lamps into `lighting`, and their pictures' records into the slot's buffer.
  u32 light_lamps(const FrameDesc& frame, FrameLighting& lighting, u8* resolve_bytes,
                  u32 views) noexcept;
  // Whether the linear image is wanted: a frame pass is registered, the UI layer exists, or the
  // encode has a look (R472), whose curve is in the encode alone.
  bool linear_wanted() const noexcept {
    return frame_pass_count_ > 0 || ui_layer_.image.valid() || resolved_.look;
  }
  bool drawn_ = false;  // a frame has been submitted, so the visibility buffer holds one
  bool last_own_target_ = false;  // and it drew into `color_`, left at TransferSrc (T378)
  // `views_` is not the last frame's any more: `update_views` or a resize came after it. The
  // measured channels read a depth through the views it was drawn with, so they are refused (T242).
  bool views_ahead_ = false;
  WorldPos last_eye_{};  // the eye of the frame last accepted, wherever `views_` stands now
  FoldListener fold_listener_ = nullptr;  // set_fold_listener (T378)
  void* fold_context_ = nullptr;
  FrameSky frame_sky_;
  u64 sky_params_address_ = 0;
  u64 frame_lamps_address_ = 0;  // frame_lamps_address()
  Vector<gfx::BufferResource> params_;       // two CullParams per view, per slot
  Vector<gfx::BufferResource> resolves_;     // one ResolveParams per view plus the lights, a slot
  Vector<gfx::BufferResource> stat_blocks_;  // host-visible copies of the argument blocks
  Vector<gfx::BufferResource> ray_params_;   // one RayVisibilityParams per view, per slot
  // Which frame each slot last carried, for `Stats::last`: its FrameDesc::frame_index and its
  // submission since the last reset.
  Vector<u64> slot_frame_;
  Vector<u64> slot_submission_;
  // The frame capture's number for the frame each slot holds, and the one being recorded (0: the
  // capture was off when it began; renderer.md, "The frame capture").
  Vector<u64> slot_capture_;
  u64 capture_frame_ = 0;
  Vector<u32> slot_pairs_;  // and the scene it culled, which a world changes between frames
  Vector<u32> slot_instances_;
  Vector<u32> slot_rt_capacity_;    // the chain's capacity each slot's frame was recorded against
  Vector<u32> slot_rt_references_;  // and the cache's reference capacity (R143: the drop's bound)
  // The water's reflection and refraction each slot's frame was recorded with (R129, S86), folded
  // into `FrameStats` with the frame's own counts rather than the last recorded frame's.
  struct SlotWater {
    bool reflect = false;
    u32 reflect_views = 0;
    f32 reflect_level_m = 0.0f;
    bool refract = false;
    u32 refract_views = 0;
    f32 refract_floor_m = 0.0f;
  };
  Vector<SlotWater> slot_water_;
  // R327: the cache's frame count each slot's frame ran its bounce to, 0 for a frame that ran none:
  // only such a frame copied its counts into the slot's statistics block.
  Vector<u32> slot_gi_frame_;
  Vector<FrameTransferCounts> slot_transfer_;  // R227: a slot's frame's; empty with the count off
  Vector<u32> slot_holes_;
  Vector<u32> slot_table_slots_;  // and what it wrote into the table set it flipped to
  Vector<u32> slot_table_pairs_;
  // Per frame slot: whether the frame recorded the cluster cache's passes (R106: a frame of a scene
  // the cache serves no instance of records none, and its words say nothing of the slots).
  Vector<u8> slot_rt_cache_;
  bool rt_cache_recording_ = false;  // the frame being recorded records them
  Vector<u64> slot_terrain_bytes_;   // per frame slot: the terrain field bytes that frame uploaded
  Vector<FrameCpu> slot_cpu_;        // per frame slot: where that frame's CPU time went
  Vector<i64> slot_submit_ns_;       // per frame slot: when its commands went to the queue (W155)
  i64 gpu_last_ns_ = 0;              // the last folded frame's last mark, host clock (W155)
  Vector<f32> slot_visibility_;      // per frame slot: what its frame passes reported
  FrameCpu frame_cpu_;               // the frame being begun and recorded's, until submit_frame
  u64 device_waits_begun_ = 0;       // this thread's device stops when begin_frame began (R228)
  i64 frame_priority_applied_ = 0;   // the level (0 to 2) last asked of `frame_thread_` (R228)
  bool frame_zones_ = false;         // `renderer.frame.zones` as `create` read it (R285)
  u32 frame_thread_ = ~0u;
  u64 frame_thread_hold_ = 0;     // a hold on that thread while its priority is the renderer's
  u8 frame_thread_prior_ = 0;     // the priority it had before (`platform::ThreadPriority`)
  GpuScene::TableUpdate tables_;  // the frame being recorded's table update; its copies are kept
  // The frame being recorded's terrain levels: its table, the fields it copies in and reads.
  GpuScene::TerrainUpdate terrain_frame_;
  // Its geometry copies by pair of buffers, and one pair's regions (R440, src/geometry_copies.h):
  // empty while runs are off; else kept, with the staged list's capacity, so no frame allocates.
  Vector<u32> geometry_order_;
  Vector<gfx::BufferCopy> geometry_regions_;
  // The frame being recorded's record upload: instances moved and ring slots' records since the
  // last frame (GpuScene::prepare_records); its lists are kept, so a frame of moves allocates none.
  GpuScene::RecordUpdate records_;
  Vector<gfx::BufferResource> retired_;  // a change's outgrown buffers, on their way to deferral
  Stats stats_;
  gfx::CommandList commands_;  // the frame between begin_frame and submit_frame
  u32 width_ = 0;
  u32 height_ = 0;
  u64 submitted_ = 0;  // frames submitted; also the slot-warmup counter
  // R377: the device's first frame marked (`gfx::mark_first_frame`), at the second `begin_frame`.
  bool first_frame_marked_ = false;
  // R377: the early resolve matched at the load and not yet taken, and the desc a failed take makes
  // it from (`take_early_resolve`).
  bool early_take_pending_ = false;
  gfx::GraphicsPipelineDesc early_resolve_desc_;
  // When the frame being recorded passed its tables, its terrain, its passes' setup and its
  // graph: what a slow frame's line names (submit_frame).
  static constexpr i64 k_slow_frame_ns = 25'000'000;
  i64 phase_ns_[5] = {};
  // Frames recorded since create, never reset: the occlusion flags' ping-pong parity, which has
  // to alternate every frame whatever frame number the caller passes and whatever reset_stats did.
  u64 recorded_ = 0;
  FramePlaces places_;  // the frame's place (frame_places.h): committed in `submit_recorded`
  u64 collected_ = 0;   // the timeline value whose statistics were last folded in
  bool flags_dirty_ = true;
  // The last frame recorded built the occlusion term's Hi-Z (R118), so this one may read it.
  bool hiz_lod_built_ = false;
  bool recording_ = false;
  bool joint_overflow_warned_ = false;   // a span longer than the scene was sized for, said once
  bool deform_overflow_warned_ = false;  // the pool budget refused a pair, said once
  bool vertex_fallback_warned_ = false;  // the index budget sent a cluster to the fallback, once
  bool shadow_fallback_warned_ = false;  // the same, for a shadow cascade's cut
  // A frame dropped instances' structures: said once per bound it met, a bit a `rt_drop_bound`
  // value (R143).
  u32 rt_overflow_warned_ = 0;
  bool rt_cache_overflow_warned_ = false;  // the cluster cache had no room for misses, said once
  u64 rt_evictions_folded_ = 0;  // the evictions the last folded frame's record took off the sum
  bool rt_micromaps_ = false;    // the last recorded frame's records named the micromaps (R120)
  Vector<u64> rt_cache_folded_;  // per frame slot: the submission whose cache words were summed
  Vector<u64> run_drop_folded_;  // ... and whose run drops were (W156-2)
  Vector<u64> rt_drop_folded_;   // per frame slot: the submission whose drop words were summed
  Vector<u8> slot_counted_;      // per frame slot: its frame counts in the drop sums
  bool count_frames_ = true;
  bool field_cut_ = true;  // G285: `field_cut`
  bool rt_hold_ = false;  // render_offscreen is redrawing a frame it grew the chain for
  // The chain's retired buffers, released on a worker when their slot comes round (R128,
  // `renderer.rt.free_on_worker`): made on the first resize that retires anything.
  struct RtFreer* rt_freer_ = nullptr;
  void retire_rt_buffer(const gfx::BufferResource& buffer);
  void release_rt_retired(u32 slot);
  // A relayout swapped in (T152): what it replaced, and the top-level structures it retired with
  // their bindless slots, each freed once the frame submitted last before it has completed.
  struct RetiredTlas {
    gfx::AccelerationStructure tlas;
    u32 slot = gfx::BindlessSet::k_invalid_slot;
    u64 after = 0;  // the timeline value of the last frame that could read it
  };
  GpuScene::RelayoutRetired relayout_retired_;
  Vector<RetiredTlas> retired_tlas_;
  void free_retired_tlas(bool all) noexcept;
  bool rt_observed_ = false;  // a frame's demand has reached the capacity policy
  // What a frame could build when the first guess's window last began (R81; `scene_grew`).
  u64 rt_guess_estimate_ = 0;
  // The ray tracing chain's capacity policy (rt_capacity.h): fed every folded frame's demand, and
  // the reason `GpuScene::resize_ray_tracing` is ever called.
  RtCapacity rt_capacity_;
  // The cluster cache's references (renderer.md, "The resident cluster structure cache"), by the
  // same arithmetic as the capacity.
  RtCapacity rt_reference_policy_;
  RtMemorySampler rt_memory_;  // R550: told at every step of the two; off, holds nothing
  // **The visible list's runs** (W51-5; renderer.md, "The visible list's runs are sized by the
  // frame"): the same arithmetic over the fullest run each folded frame filled, with its own
  // headroom and step, and the step that applies it (scene_renderer_runs.cpp). Set at a scene's
  // first folded frame; the stride is its limit.
  RtCapacity run_policy_;
  bool run_policy_set_ = false;
  // **A step that is headroom waits for a frame that allocates anyway** (F45; rt_capacity.h,
  // `StepDeferral`): the step the policy asked for with no run dropped, and the frame thread's
  // allocations and buffers, less a flight's bookkeeping, at the end of the last submission (the
  // frame's start: a host's turn comes after it), which `step_runs` reads the frame's own against.
  StepDeferral run_deferral_;
  u64 run_mark_allocations_ = ~u64{0};
  u64 run_mark_buffers_ = ~u64{0};
  // The buffers a lay-out of the runs retires (four at most: the list, the vertex path's records,
  // the pool's blocks and slots), kept so that a step allocates no list for them (F45).
  Vector<gfx::BufferResource> runs_retired_;
  void mark_run_frame() noexcept;  // the frame's start, for `step_runs`
  void step_runs(i64 now_ns);
  u32 first_runs() const noexcept;  // the runs' first bound for the scene (W156), 0 for the stride
  u64 submit_recorded(const FrameDesc& frame, std::string* error);  // one frame, as submitted
  // A tail laid the runs out at the first bound, and no frame drawn since has been measured: set by
  // the arrival, not read off the scene, since a `begin_frame` may fit the runs from a frame drawn
  // before it (W156-2).
  bool runs_measure_ = false;
  bool resize_runs(u32 capacity, f64 now);  // false: refused, the runs as they were (counted)
  // Resizes the chain to `capacity` when it differs, waiting for the device first. False only when
  // the allocation failed, in which case the chain keeps nothing and the frame must not be drawn.
  // `references` 0 keeps the cache's reference capacity.
  bool apply_rt_capacity(u32 capacity, std::string* error, bool beyond_budget = false,
                         u32 references = 0);
  // **A step made on the worker** (R152; renderer.md, "A step is made on the worker"): asked for by
  // `begin_frame` when the policy answers with another capacity, made by the worker that frees the
  // retired buffers, and taken by the first `begin_frame` that finds it made (or, when the chain
  // is already short of the demand read back, waited for). `cancel_rt_step` waits for one and
  // drops it: whoever resizes on its own thread does that first.
  bool rt_step_pending() const noexcept;
  bool start_rt_step(u32 capacity, u32 references);
  bool take_rt_step(bool wait);
  void cancel_rt_step();
  void note_rt_step(u32 before, u32 references_before);
  void note_rt_bytes() noexcept;
  // **The cluster cache grown from use** (R268; rt_cache_growth.h; renderer.md, "The cache grown
  // from use"): the policy fed each folded frame's overflow, the MiB it last asked for (0: none),
  // the submission number of the first frame recorded against the cache as it is, and the step a
  // `begin_frame` that took none of the chain's asks of the worker or takes from it.
  RtCacheGrowth rt_cache_growth_;
  u32 rt_cache_grow_to_ = 0;
  u64 rt_cache_grown_at_ = 0;
  void reset_rt_cache_growth();
  void note_rt_cache_grown() noexcept;
  void step_rt_cache();
};

}  // namespace engine::renderer
